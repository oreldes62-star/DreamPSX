#include <kos.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dreampsx/audio_buffer.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include "dreampsx/disc_image.h"
#include "dreampsx/kos_audio_backend.h"
#include "dreampsx/machine.h"

#define AUDIO_FRAMES_PER_TICK 441u
#define PSX_MASTER_CYCLES_PER_10MS 338688u

/* Keep the PS1 backing stores in static BSS: the target has 16 MiB RAM. */
static uint8_t psx_ram[PSX_RAM_SIZE];
static uint8_t psx_bios[PSX_BIOS_SIZE];
static uint16_t psx_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxMachine psx_machine;
static PsxDreamcastAudioStream audio_stream;
static PsxKosAudioBackend audio_backend;
static PsxDiscImage game_disc;
/* Keep one persistent GD-ROM handle for every CUE FILE entry. */
static file_t game_bin_files[PSX_DISC_MAX_FILES];
static char game_bin_names[PSX_DISC_MAX_FILES][128];
static size_t game_bin_sizes[PSX_DISC_MAX_FILES];
static PsxDiscFileSource game_bin_sources[PSX_DISC_MAX_FILES];
static size_t game_bin_count;
static bool game_bin_handles_initialized;
static char game_cue_text[4096];
static size_t game_cue_size;

static void write_le32(uint8_t *destination, uint32_t value)
{
    destination[0] = (uint8_t)value;
    destination[1] = (uint8_t)(value >> 8u);
    destination[2] = (uint8_t)(value >> 16u);
    destination[3] = (uint8_t)(value >> 24u);
}

/* Load a user-supplied 512 KiB PS1 BIOS from the Dreamcast boot disc.
 * The BIOS is deliberately not bundled with DreamPSX.
 */
static bool load_psx_bios_from_disc(void)
{
    static const char *bios_path = "/cd/PSXBIOS.BIN";
    file_t file;
    ssize_t file_size;
    size_t offset = 0u;
    bool success = false;

    file = fs_open(bios_path, O_RDONLY);
    if (file == FILEHND_INVALID) return false;

    file_size = fs_total(file);
    if (file_size != (ssize_t)sizeof(psx_bios)) {
        printf("BIOS: %s must be exactly %u bytes (found %ld)\n",
               bios_path, (unsigned)sizeof(psx_bios), (long)file_size);
        fs_close(file);
        return false;
    }

    while (offset < sizeof(psx_bios)) {
        const ssize_t count = fs_read(file, psx_bios + offset,
                                      sizeof(psx_bios) - offset);
        if (count <= 0) break;
        offset += (size_t)count;
    }

    if (offset == sizeof(psx_bios)) success = true;
    if (fs_close(file) != 0) success = false;
    if (!success) memset(psx_bios, 0, sizeof(psx_bios));
    return success;
}

/* Random-access bridge: the BIN stays on the Dreamcast disc and only
 * individual raw sectors are read into the core's bounded sector buffer. */
static bool read_game_bin_at(void *context, size_t offset,
                             void *destination, size_t length)
{
    file_t file = *(const file_t *)context;
    size_t completed = 0u;

    if (file == FILEHND_INVALID || offset > 0x7fffffffu ||
        length > 0x7fffffffu - offset ||
        fs_seek(file, (off_t)offset, SEEK_SET) != (off_t)offset)
        return false;

    while (completed < length) {
        const ssize_t count = fs_read(file,
            (uint8_t *)destination + completed, length - completed);
        if (count <= 0) return false;
        completed += (size_t)count;
    }
    return true;
}

/* The current Dreamcast frontend resolves each CUE FILE against a
 * root-level file on the GD-ROM. Each handle remains open for random reads. */
static char cue_upper(char value)
{
    if (value >= 'a' && value <= 'z')
        return (char)(value - ('a' - 'A'));
    return value;
}

static bool cue_text_equal(const char *text, size_t length,
                           const char *expected)
{
    size_t i;
    for (i = 0u; i < length && expected[i] != '\0'; ++i)
        if (cue_upper(text[i]) != cue_upper(expected[i])) return false;
    return i == length && expected[i] == '\0';
}

static bool cue_bin_filenames(const char *cue, size_t cue_size,
                              char filenames[PSX_DISC_MAX_FILES][128],
                              size_t *file_count)
{
    size_t position = 0u, count = 0u;
    if (!cue || !filenames || !file_count) return false;

    while (position < cue_size) {
        size_t end = position, p, name_start, name_length;
        while (end < cue_size && cue[end] != '\n') ++end;
        p = position;
        while (p < end && (cue[p] == ' ' || cue[p] == '\t' ||
                           cue[p] == '\r')) ++p;
        if (end - p >= 4u && cue_text_equal(cue + p, 4u, "FILE") &&
            (p + 4u == end || cue[p + 4u] == ' ' ||
             cue[p + 4u] == '\t')) {
            p += 4u;
            while (p < end && (cue[p] == ' ' || cue[p] == '\t')) ++p;
            if (p >= end || cue[p++] != '"') return false;
            name_start = p;
            while (p < end && cue[p] != '"') ++p;
            name_length = p - name_start;
            if (p >= end || name_length == 0u ||
                name_length >= sizeof(filenames[0]) ||
                memchr(cue + name_start, '/', name_length) != NULL ||
                memchr(cue + name_start, '\\', name_length) != NULL)
                return false;
            if (count >= PSX_DISC_MAX_FILES) return false;
            memcpy(filenames[count], cue + name_start, name_length);
            filenames[count][name_length] = '\0';
            ++p;
            while (p < end && (cue[p] == ' ' || cue[p] == '\t')) ++p;
            if (!cue_text_equal(cue + p, end - p, "BINARY")) return false;
            for (size_t i = 0u; i + 1u < count; ++i) {
                size_t j = 0u;
                while (filenames[i][j] && filenames[count][j] &&
                       cue_upper(filenames[i][j]) ==
                       cue_upper(filenames[count][j])) ++j;
                if (filenames[i][j] == '\0' && filenames[count][j] == '\0')
                    return false;
            }
            ++count;
        }
        position = end + (end < cue_size ? 1u : 0u);
    }
    *file_count = count;
    return count != 0u;
}

static void close_psx_game_disc_file(void)
{
    if (game_bin_handles_initialized) {
      for (size_t i = 0u; i < PSX_DISC_MAX_FILES; ++i) {
        if (game_bin_files[i] != FILEHND_INVALID) {
            fs_close(game_bin_files[i]);
            game_bin_files[i] = FILEHND_INVALID;
        }
        game_bin_sizes[i] = 0u;
        memset(&game_bin_sources[i], 0, sizeof(game_bin_sources[i]));
      }
    }
    game_bin_count = 0u;
    game_cue_size = 0u;
}

/* Open every FILE named by GAME.CUE and keep all handles alive while mounted. */
static bool open_psx_game_disc(void)
{
    file_t cue_file;
    ssize_t cue_size;
    size_t completed = 0u;

    if (!game_bin_handles_initialized) {
        for (size_t i = 0u; i < PSX_DISC_MAX_FILES; ++i)
            game_bin_files[i] = FILEHND_INVALID;
        game_bin_handles_initialized = true;
    } else {
        close_psx_game_disc_file();
    }

    cue_file = fs_open("/cd/GAME.CUE", O_RDONLY);
    if (cue_file == FILEHND_INVALID) {
        printf("DISC: /cd/GAME.CUE not found\n");
        return false;
    }
    cue_size = fs_total(cue_file);
    if (cue_size <= 0 || (size_t)cue_size > sizeof(game_cue_text)) {
        fs_close(cue_file);
        printf("DISC: GAME.CUE is empty or exceeds 4096 bytes\n");
        return false;
    }
    while (completed < (size_t)cue_size) {
        const ssize_t count = fs_read(cue_file, game_cue_text + completed,
                                      (size_t)cue_size - completed);
        if (count <= 0) break;
        completed += (size_t)count;
    }
    fs_close(cue_file);
    if (completed != (size_t)cue_size ||
        !cue_bin_filenames(game_cue_text, completed, game_bin_names,
                           &game_bin_count)) {
        printf("DISC: invalid CUE, unsupported BIN path or too many FILE entries\n");
        close_psx_game_disc_file();
        return false;
    }

    game_cue_size = completed;
    for (size_t i = 0u; i < game_bin_count; ++i) {
        char bin_path[160];
        ssize_t bin_size;
        if (snprintf(bin_path, sizeof(bin_path), "/cd/%s",
                     game_bin_names[i]) >= (int)sizeof(bin_path)) {
            printf("DISC: BIN filename is too long\n");
            close_psx_game_disc_file();
            return false;
        }
        game_bin_files[i] = fs_open(bin_path, O_RDONLY);
        if (game_bin_files[i] == FILEHND_INVALID) {
            printf("DISC: referenced BIN file not found: %s\n", bin_path);
            close_psx_game_disc_file();
            return false;
        }
        bin_size = fs_total(game_bin_files[i]);
        if (bin_size <= 0 || (uint64_t)bin_size > 0x7fffffffu) {
            printf("DISC: referenced BIN file is empty or exceeds random-read limits: %s\n",
                   bin_path);
            close_psx_game_disc_file();
            return false;
        }
        game_bin_sizes[i] = (size_t)bin_size;
        game_bin_sources[i].name = game_bin_names[i];
        game_bin_sources[i].source = NULL;
        game_bin_sources[i].source_size = game_bin_sizes[i];
        game_bin_sources[i].read_at = read_game_bin_at;
        game_bin_sources[i].read_context = &game_bin_files[i];
        printf("DISC: opened %s (%lu bytes)\n", bin_path,
               (unsigned long)game_bin_sizes[i]);
    }
    printf("DISC: %lu BIN file(s), independent file-backed sector reads enabled\n",
           (unsigned long)game_bin_count);
    return true;
}

/* Probe the actual GD-ROM-backed CUE/BIN sources before mounting the
 * CD-ROM device. Read the PVD and its declared root directory, not a
 * hard-coded test-fixture LBA, so failures identify the exact media layer.
 */
static bool probe_psx_game_disc(void)
{
    uint8_t sector[PSX_DISC_SECTOR_DATA_SIZE];
    const uint8_t *root;
    uint32_t root_lba, root_size, volume_sectors;
    bool ok = false;

    if (!psx_disc_mount_cue_files(&game_disc, game_cue_text, game_cue_size,
            game_bin_sources, game_bin_count)) {
        printf("DISC DIAG: CUE/BIN layout rejected by parser\n");
        return false;
    }
    if (!psx_disc_read_sector(&game_disc, 16u, sector)) {
        printf("DISC DIAG: physical read failed at ISO PVD LBA 16\n");
        goto done;
    }
    if (sector[0] != 1u || memcmp(sector + 1u, "CD001", 5u) != 0 ||
        sector[6] != 1u) {
        printf("DISC DIAG: invalid ISO PVD signature/version at LBA 16\n");
        goto done;
    }

    volume_sectors = (uint32_t)sector[80] |
        ((uint32_t)sector[81] << 8u) |
        ((uint32_t)sector[82] << 16u) |
        ((uint32_t)sector[83] << 24u);
    if (volume_sectors != (((uint32_t)sector[84] << 24u) |
        ((uint32_t)sector[85] << 16u) |
        ((uint32_t)sector[86] << 8u) | (uint32_t)sector[87]) ||
        volume_sectors <= 16u) {
        printf("DISC DIAG: invalid ISO volume-sector count in PVD\n");
        goto done;
    }
    root = sector + 156u;
    if (root[0] < 34u || root[1] != 0u ||
        (root[25] & 0x02u) == 0u ||
        ((uint32_t)root[2] | ((uint32_t)root[3] << 8u) |
         ((uint32_t)root[4] << 16u) | ((uint32_t)root[5] << 24u)) !=
        (((uint32_t)root[6] << 24u) | ((uint32_t)root[7] << 16u) |
         ((uint32_t)root[8] << 8u) | (uint32_t)root[9]) ||
        ((uint32_t)root[10] | ((uint32_t)root[11] << 8u) |
         ((uint32_t)root[12] << 16u) | ((uint32_t)root[13] << 24u)) !=
        (((uint32_t)root[14] << 24u) | ((uint32_t)root[15] << 16u) |
         ((uint32_t)root[16] << 8u) | (uint32_t)root[17])) {
        printf("DISC DIAG: invalid root-directory record in ISO PVD\n");
        goto done;
    }
    root_lba = (uint32_t)root[2] | ((uint32_t)root[3] << 8u) |
               ((uint32_t)root[4] << 16u) | ((uint32_t)root[5] << 24u);
    root_size = (uint32_t)root[10] | ((uint32_t)root[11] << 8u) |
                ((uint32_t)root[12] << 16u) | ((uint32_t)root[13] << 24u);
    if (root_size == 0u || root_lba >= volume_sectors ||
        (uint64_t)root_size >
            ((uint64_t)volume_sectors - root_lba) * PSX_DISC_SECTOR_DATA_SIZE) {
        printf("DISC DIAG: root-directory extent lies outside ISO volume\n");
        goto done;
    }
    if (!psx_disc_read_sector(&game_disc, root_lba, sector)) {
        printf("DISC DIAG: root directory sector unreadable at LBA %lu\n",
               (unsigned long)root_lba);
        goto done;
    }
    if (sector[0] < 34u || sector[32] != 1u || sector[33] != 0u) {
        printf("DISC DIAG: root directory data invalid at LBA %lu\n",
               (unsigned long)root_lba);
        goto done;
    }
    printf("DISC DIAG: GD-ROM BIN reads OK; PVD LBA16 and root LBA%lu verified\n",
           (unsigned long)root_lba);
    ok = true;

done:
    psx_disc_unmount(&game_disc);
    return ok;
}

/* Diagnose the complete ISO boot chain before the machine loader runs.
 * This keeps media-read failures separate from SYSTEM.CNF/EXE failures. */
static bool diagnose_iso_boot_chain(void)
{
    PsxIso9660 iso;
    PsxIso9660File system_cnf, executable;
    PsxBootConfig config;
    uint8_t cnf_data[2048];
    uint8_t exe_header[PSX_EXE_HEADER_SIZE];
    bool ok = false;

    /* probe_psx_game_disc() deliberately unmounts its temporary image. */
    if (!psx_disc_mount_cue_files(&game_disc, game_cue_text, game_cue_size,
            game_bin_sources, game_bin_count)) {
        printf("BOOT DIAG: CUE/BIN remount failed before ISO inspection\\n");
        return false;
    }
    if (!psx_iso9660_mount_disc(&iso, &game_disc)) {
        printf("BOOT DIAG: ISO9660 mount failed after sector probe\\n");
        goto done;
    }
    printf("BOOT DIAG: ISO9660 OK; volume=%lu root=%lu size=%lu\\n",
           (unsigned long)iso.volume_sectors, (unsigned long)iso.root_lba,
           (unsigned long)iso.root_size);

    if (!psx_iso9660_lookup(&iso, "/SYSTEM.CNF", &system_cnf) ||
        system_cnf.directory || system_cnf.size == 0u ||
        system_cnf.size > sizeof(cnf_data)) {
        printf("BOOT DIAG: SYSTEM.CNF lookup/size failed\\n");
        goto done;
    }
    if (!psx_iso9660_read(&iso, &system_cnf, 0u, cnf_data,
                          system_cnf.size)) {
        printf("BOOT DIAG: SYSTEM.CNF read failed (LBA=%lu size=%lu)\\n",
               (unsigned long)system_cnf.lba,
               (unsigned long)system_cnf.size);
        goto done;
    }
    if (!psx_boot_config_parse((const char *)cnf_data, system_cnf.size,
                               &config)) {
        printf("BOOT DIAG: SYSTEM.CNF BOOT/BOOT2 line rejected\\n");
        goto done;
    }
    printf("BOOT DIAG: SYSTEM.CNF OK; path=%s\\n", config.boot_path);

    if (!psx_iso9660_lookup(&iso, config.boot_path, &executable) ||
        executable.directory) {
        printf("BOOT DIAG: executable not found: %s\\n", config.boot_path);
        goto done;
    }
    if (executable.size < PSX_EXE_HEADER_SIZE ||
        executable.size > PSX_RAM_SIZE + PSX_EXE_HEADER_SIZE) {
        printf("BOOT DIAG: executable size invalid (%lu bytes)\\n",
               (unsigned long)executable.size);
        goto done;
    }
    if (!psx_iso9660_read(&iso, &executable, 0u, exe_header,
                          sizeof(exe_header))) {
        printf("BOOT DIAG: EXE header read failed (LBA=%lu)\\n",
               (unsigned long)executable.lba);
        goto done;
    }
    if (memcmp(exe_header, "PS-X EXE", 8u) != 0) {
        printf("BOOT DIAG: invalid PS-X EXE signature at LBA=%lu\\n",
               (unsigned long)executable.lba);
        goto done;
    }
    printf("BOOT DIAG: PS-X EXE header OK; LBA=%lu size=%lu\\n",
           (unsigned long)executable.lba,
           (unsigned long)executable.size);
    ok = true;

done:
    psx_iso9660_unmount(&iso);
    psx_disc_unmount(&game_disc);
    return ok;
}

/* With a BIOS present, mount the CUE's tracks and let BIOS issue CD-ROM
 * commands. Every BIN stays on the GD-ROM behind its own random-read handle. */
static bool mount_psx_game_disc(void)
{
    if (!open_psx_game_disc()) return false;
    if (!probe_psx_game_disc()) {
        close_psx_game_disc_file();
        return false;
    }
    if (!psx_disc_mount_cue_files(&game_disc, game_cue_text, game_cue_size,
            game_bin_sources, game_bin_count)) {
        printf("DISC DIAG: CUE/BIN remount failed after successful sector probe\n");
        close_psx_game_disc_file();
        return false;
    }
    if (!psx_cdrom_mount_disc(&psx_machine.cdrom, &game_disc)) {
        printf("DISC DIAG: sector reads pass, but CD-ROM device rejected mounted disc\n");
        psx_disc_unmount(&game_disc);
        close_psx_game_disc_file();
        return false;
    }

    psx_irq_set_line(&psx_machine.irq, 2u,
                     psx_cdrom_irq_output(&psx_machine.cdrom));
    psx_machine_refresh_interrupts(&psx_machine);
    printf("DISC: multi-file media mounted for BIOS CD-ROM access\n");
    return true;
}

/* Without a BIOS, boot a homebrew PS-X EXE through SYSTEM.CNF. */
static bool boot_psx_program_from_disc(void)
{
    PsxBootConfig config;
    uint8_t probe_sector[PSX_DISC_SECTOR_DATA_SIZE];

    psx_machine_reset(&psx_machine);
    if (!open_psx_game_disc()) return false;

    /* Verify real GD-ROM reads before the ISO/EXE loader is entered. */
    if (!probe_psx_game_disc()) {
        close_psx_game_disc_file();
        return false;
    }
    if (!diagnose_iso_boot_chain()) {
        close_psx_game_disc_file();
        return false;
    }
    if (!psx_machine_boot_from_cue_files(&psx_machine,
            game_cue_text, game_cue_size, game_bin_sources,
            game_bin_count, &config)) {
        printf("DISC DIAG: media sectors readable, but ISO/SYSTEM.CNF/PS-X EXE boot failed\n");
        close_psx_game_disc_file();
        return false;
    }
    if (!psx_gpu_gp1_write(&psx_machine.gpu, 0x05000000u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x060c0200u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x07040010u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x08000001u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x03000000u)) {
        printf("GPU: homebrew display initialization failed\n");
        psx_cdrom_unmount(&psx_machine.cdrom);
        close_psx_game_disc_file();
        return false;
    }
    psx_irq_set_line(&psx_machine.irq, 2u,
                     psx_cdrom_irq_output(&psx_machine.cdrom));
    psx_machine_refresh_interrupts(&psx_machine);
    printf("PS1: homebrew executable started at 0x%08lx (%s)\n",
           (unsigned long)psx_machine.cpu.pc, config.boot_path);
    return true;
}

/* Execute one known R3000A instruction on the actual Dreamcast target. */
static bool run_cpu_smoke_test(void)
{
    const uint32_t addiu_t0_zero_42 = 0x2408002au;
    write_le32(psx_ram, addiu_t0_zero_42);
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    psx_machine.cpu.delay_slot_pending = false;
    if (!psx_machine_step(&psx_machine)) return false;
    return psx_cpu_read_gpr(&psx_machine.cpu, 8u) == 42u &&
           psx_machine.cpu.pc == 4u;
}

/* Fetch and execute the first instruction from the real R3000A reset vector. */
static bool run_bios_reset_vector_smoke_test(void)
{
    write_le32(psx_bios, 0x2408002au); /* ADDIU t0, zero, 42 */
    psx_machine_reset(&psx_machine);

    if (psx_machine.cpu.pc != PSX_CPU_RESET_PC ||
        psx_machine.cpu.pc != 0xbfc00000u)
        return false;
    if (!psx_machine_step(&psx_machine)) return false;

    return psx_cpu_read_gpr(&psx_machine.cpu, 8u) == 42u &&
           psx_machine.cpu.pc == 0xbfc00004u;
}

/* Verify a taken branch executes its delay-slot instruction before the target. */
static bool run_branch_delay_smoke_test(void)
{
    psx_machine_reset(&psx_machine);
    if (!psx_memory_write32(&psx_machine.memory, 0u, 0x10000001u) ||
        !psx_memory_write32(&psx_machine.memory, 4u, 0x24090007u) ||
        !psx_memory_write32(&psx_machine.memory, 8u, 0x240a0009u))
        return false;

    if (!psx_machine_step(&psx_machine) ||
        !psx_machine.cpu.delay_slot_pending)
        return false;
    if (!psx_machine_step(&psx_machine) ||
        psx_machine.cpu.delay_slot_pending ||
        psx_cpu_read_gpr(&psx_machine.cpu, 9u) != 7u ||
        psx_machine.cpu.pc != 8u)
        return false;
    if (!psx_machine_step(&psx_machine)) return false;
    return psx_cpu_read_gpr(&psx_machine.cpu, 10u) == 9u &&
           psx_machine.cpu.pc == 12u;
}

/* Exercise CPU SW/LW through the mapped bus, including the load delay. */
static bool run_ram_bus_smoke_test(void)
{
    static const uint32_t program[] = {
        0x24080100u, /* ADDIU t0, zero, 0x100 */
        0x24091234u, /* ADDIU t1, zero, 0x1234 */
        0xad090000u, /* SW t1, 0(t0) */
        0x8d0a0000u, /* LW t2, 0(t0) */
        0x240b002au  /* ADDIU t3, zero, 42: load-delay interlock */
    };
    uint32_t stored = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }
    if (!psx_bus_read32(&psx_machine.bus, 0x80000100u, &stored))
        return false;
    return stored == 0x1234u &&
           psx_cpu_read_gpr(&psx_machine.cpu, 10u) == 0x1234u &&
           psx_cpu_read_gpr(&psx_machine.cpu, 11u) == 42u;
}

/* Send a real GP0 fill command from R3000A code through the MMIO bus. */
static bool run_gpu_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GPU GP0 */
        0x3c090200u, /* LUI t1, 0x0200: red fill command */
        0x352900ffu, /* ORI t1, t1, 0x00ff */
        0xad090000u, /* SW t1, 0(t0): GP0 command */
        0x3c09000au, /* LUI t1, 0x000a: y = 10, x = 0 */
        0xad090000u, /* SW t1, 0(t0): XY */
        0x3c090001u, /* LUI t1, 0x0001 */
        0x35290010u, /* ORI t1, t1, 0x0010: 16 x 1 */
        0xad090000u, /* SW t1, 0(t0): WH */
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081814u, /* ORI t0, t0, 0x1814: GPUSTAT */
        0x8d090000u, /* LW t1, 0(t0): read GPU status */
        0x00000000u, /* NOP: respect the R3000A load delay */
        0x240a0100u, /* ADDIU t2, zero, 0x100 */
        0xad490000u  /* SW t1, 0(t2): save GPUSTAT in RAM */
    };
    uint16_t pixel = 0u;
    uint32_t gpu_status = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (unsigned step = 0u; step < 16u; ++step) {
        if (!psx_machine_step(&psx_machine)) return false;
    }
    return psx_gpu_vram_read(&psx_machine.gpu, 0u, 10u, &pixel) &&
           pixel == 0x001fu &&
           psx_gpu_vram_read(&psx_machine.gpu, 15u, 10u, &pixel) &&
           pixel == 0x001fu &&
           psx_bus_read32(&psx_machine.bus, 0x00000100u, &gpu_status) &&
           (gpu_status & (1u << 26u)) != 0u;
}

/* Upload one VRAM pixel, then read it back through CPU GPUREAD. */
static bool run_gpu_vram_roundtrip_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GPU GP0 */
        0x3c09a000u, /* LUI t1, 0xa000: CPU-to-VRAM upload */
        0xad090000u, /* SW t1, 0(t0): A0 command */
        0x3c09001eu, /* LUI t1, 0x001e: y = 30 */
        0x35290014u, /* ORI t1, t1, 20: x = 20 */
        0xad090000u, /* SW t1, 0(t0): XY */
        0x3c090001u, /* LUI t1, 1 */
        0x35290003u, /* ORI t1, t1, 3: 3 x 1 pixels */
        0xad090000u, /* SW t1, 0(t0): WH */
        0x3c092222u, /* LUI t1, 0x2222 */
        0x35291111u, /* ORI t1, t1, 0x1111 */
        0xad090000u, /* SW t1, 0(t0): pixels 0 and 1 */
        0x3c09deadu, /* LUI t1, 0xdead */
        0x35293333u, /* ORI t1, t1, 0x3333 */
        0xad090000u, /* SW t1, 0(t0): pixel 2 (upper half ignored) */
        0x3c09c000u, /* LUI t1, 0xc000: VRAM-to-CPU readback */
        0xad090000u, /* SW t1, 0(t0): C0 command */
        0x3c09001eu, /* LUI t1, 0x001e: same Y */
        0x35290014u, /* ORI t1, t1, 20: same X */
        0xad090000u, /* SW t1, 0(t0): XY */
        0x3c090001u, /* LUI t1, 1 */
        0x35290003u, /* ORI t1, t1, 3: 3 x 1 pixels */
        0xad090000u, /* SW t1, 0(t0): WH */
        0x3c0a1f80u, /* LUI t2, 0x1f80 */
        0x354a1814u, /* ORI t2, t2, 0x1814: GPU GP1 */
        0x3c090400u, /* LUI t1, 0x0400 */
        0x35290003u, /* ORI t1, t1, 3: GPUREAD-to-CPU DMA direction */
        0xad490000u, /* SW t1, 0(t2): GP1(04h) */
        0x8d490000u, /* LW t1, 0(t2): GPUSTAT while readback is pending */
        0x00000000u, /* NOP: respect the R3000A load delay */
        0xac090108u, /* SW t1, 0x108(zero): save pending-transfer status */
        0x8d090000u, /* LW t1, 0(t0): read pixels 0 and 1 */
        0x00000000u, /* NOP: respect the R3000A load delay */
        0xac090100u, /* SW t1, 0x100(zero): save first GPUREAD word */
        0x8d090000u, /* LW t1, 0(t0): read pixel 2 */
        0x00000000u, /* NOP: respect the R3000A load delay */
        0xac090104u, /* SW t1, 0x104(zero): save second GPUREAD word */
        0x8d490000u, /* LW t1, 0(t2): GPUSTAT after final pixel */
        0x00000000u, /* NOP: respect the R3000A load delay */
        0xac09010cu  /* SW t1, 0x10c(zero): save completed-transfer status */
    };
    uint16_t pixel = 0u;
    uint32_t first_readback = 0u;
    uint32_t second_readback = 0u;
    uint32_t pending_status = 0u;
    uint32_t completed_status = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 20u, 30u, &pixel) &&
           pixel == 0x1111u &&
           psx_gpu_vram_read(&psx_machine.gpu, 21u, 30u, &pixel) &&
           pixel == 0x2222u &&
           psx_gpu_vram_read(&psx_machine.gpu, 22u, 30u, &pixel) &&
           pixel == 0x3333u &&
           psx_bus_read32(&psx_machine.bus, 0x00000100u, &first_readback) &&
           first_readback == 0x22221111u &&
           psx_bus_read32(&psx_machine.bus, 0x00000104u, &second_readback) &&
           second_readback == 0x00003333u &&
           psx_bus_read32(&psx_machine.bus, 0x00000108u, &pending_status) &&
           (pending_status & (1u << 27u)) != 0u &&
           (pending_status & (1u << 25u)) != 0u &&
           psx_bus_read32(&psx_machine.bus, 0x0000010cu, &completed_status) &&
           (completed_status & (1u << 27u)) == 0u &&
           (completed_status & (1u << 25u)) == 0u;
}

/* Drive a real channel-2 manual DMA upload from R3000A MMIO writes. */
static bool run_gpu_dma_manual_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c09a000u, /* LUI t1, 0xa000: CPU-to-VRAM */
        0xad090000u, /* SW t1, 0(t0): A0 */
        0x3c09001eu, /* LUI t1, 0x001e: y = 30 */
        0x35290014u, /* ORI t1, t1, 20: x = 20 */
        0xad090000u, /* SW t1, 0(t0): XY */
        0x3c090001u, /* LUI t1, 1 */
        0x35290003u, /* ORI t1, t1, 3: 3 x 1 pixels */
        0xad090000u, /* SW t1, 0(t0): WH */
        0x3c0a1f80u, /* LUI t2, 0x1f80 */
        0x354a1814u, /* ORI t2, t2, 0x1814: GP1 */
        0x3c090400u, /* LUI t1, 0x0400 */
        0x35290002u, /* ORI t1, t1, 2: DMA direction RAM-to-GP0 */
        0xad490000u, /* SW t1, 0(t2): GP1(04h) */
        0x3c0b1f80u, /* LUI t3, 0x1f80 */
        0x356b1080u, /* ORI t3, t3, 0x1080: DMA register base */
        0x24090200u, /* ADDIU t1, zero, 0x200: source MADR */
        0xad690020u, /* SW t1, 0x20(t3): channel 2 MADR */
        0x24090002u, /* ADDIU t1, zero, 2: two payload words */
        0xad690024u, /* SW t1, 0x24(t3): channel 2 BCR */
        0x3c0c1f80u, /* LUI t4, 0x1f80 */
        0x358c10f0u, /* ORI t4, t4, 0x10f0: DPCR */
        0x3c090765u, /* LUI t1, 0x0765 */
        0x35294b21u, /* ORI t1, t1, 0x4b21: enable GPU DMA channel */
        0xad890000u, /* SW t1, 0(t4): DPCR */
        0x3c091100u, /* LUI t1, 0x1100: START + manual TRIGGER */
        0x35290001u, /* ORI t1, t1, 1: RAM-to-device */
        0xad690028u  /* SW t1, 0x28(t3): arm channel 2 */
    };
    uint16_t pixel = 0u;
    uint32_t chcr = 0u;
    uint32_t dicr = 0u;

    psx_machine_reset(&psx_machine);
    if (!psx_memory_write32(&psx_machine.memory, 0x200u, 0x22221111u) ||
        !psx_memory_write32(&psx_machine.memory, 0x204u, 0xdead3333u))
        return false;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 20u, 30u, &pixel) &&
           pixel == 0x1111u &&
           psx_gpu_vram_read(&psx_machine.gpu, 21u, 30u, &pixel) &&
           pixel == 0x2222u &&
           psx_gpu_vram_read(&psx_machine.gpu, 22u, 30u, &pixel) &&
           pixel == 0x3333u &&
           psx_bus_read32(&psx_machine.bus, 0x1f8010a8u, &chcr) &&
           (chcr & (1u << 24u)) == 0u &&
           psx_bus_read32(&psx_machine.bus, 0x1f8010f4u, &dicr) &&
           (dicr & (1u << 26u)) != 0u &&
           psx_dma_data_words_transferred(&psx_machine.dma) == 2u &&
           psx_dma_manual_words_transferred(&psx_machine.dma) == 2u;
}

/* Rasterize a flat-shaded PS1 triangle through CPU GP0 MMIO. */
static bool run_gpu_triangle_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c092000u, /* LUI t1, 0x2000: flat triangle, red */
        0x352900ffu, /* ORI t1, t1, 0x00ff */
        0xad090000u, /* SW t1, 0(t0): command + color */
        0x3c090064u, /* LUI t1, 0x0064: y = 100 */
        0x35290064u, /* ORI t1, t1, 100: x = 100 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 */
        0x3c090064u, /* LUI t1, 0x0064: y = 100 */
        0x35290068u, /* ORI t1, t1, 104: x = 104 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 */
        0x3c090068u, /* LUI t1, 0x0068: y = 104 */
        0x35290064u, /* ORI t1, t1, 100: x = 100 */
        0xad090000u  /* SW t1, 0(t0): vertex 2 */
    };
    uint16_t inside = 0u;
    uint16_t outside = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 101u, 101u, &inside) &&
           inside == 0x001fu &&
           psx_gpu_vram_read(&psx_machine.gpu, 103u, 103u, &outside) &&
           outside == 0u;
}

/* Interpolate three vertex colors through the CPU GP0 command path. */
static bool run_gpu_gouraud_triangle_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c092000u, /* LUI t1, 0x2000 */
        0x352900ffu, /* ORI t1, t1, 0x00ff: red vertex 0 */
        0xad090000u, /* SW t1, 0(t0): Gouraud triangle command */
        0x3c090064u, /* LUI t1, 0x0064: y = 100 */
        0x35290064u, /* ORI t1, t1, 100: x = 100 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 (100,100) */
        0x3c090000u, /* LUI t1, 0: green vertex 1 */
        0x3529ff00u, /* ORI t1, t1, 0xff00 */
        0xad090000u, /* SW t1, 0(t0): color 1 */
        0x3c090064u, /* LUI t1, 0x0064: y = 100 */
        0x35290068u, /* ORI t1, t1, 104: x = 104 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 (104,100) */
        0x3c0900ffu, /* LUI t1, 0x00ff: blue vertex 2 */
        0x35290000u, /* ORI t1, t1, 0 */
        0xad090000u, /* SW t1, 0(t0): color 2 */
        0x3c090068u, /* LUI t1, 0x0068: y = 104 */
        0x35290064u, /* ORI t1, t1, 100: x = 100 */
        0xad090000u  /* SW t1, 0(t0): vertex 2 (100,104) */
    };
    uint16_t interpolated = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 101u, 101u, &interpolated) &&
           interpolated == 0x2d67u;
}

/* Sample a 15-bit VRAM texture through a CPU-submitted GP0 triangle. */
static bool run_gpu_textured_triangle_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c09a000u, /* LUI t1, 0xa000: upload one texture pixel */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c090001u, /* LUI t1, 1: transfer Y = 1 */
        0x35290001u, /* ORI t1, t1, 1: transfer X = 1 */
        0xad090000u, /* SW t1, 0(t0): transfer origin */
        0x3c090001u, /* LUI t1, 1: transfer height = 1 */
        0x35290001u, /* ORI t1, t1, 1: transfer width = 1 */
        0xad090000u, /* SW t1, 0(t0): transfer dimensions */
        0x24094210u, /* ADDIU t1, zero, 0x4210: RGB555 texture */
        0xad090000u, /* SW t1, 0(t0): upload texture pixel */
        0x3c092500u, /* LUI t1, 0x2500: raw textured triangle */
        0xad090000u, /* SW t1, 0(t0): command */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x352902bcu, /* ORI t1, t1, 700: x = 700 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u, /* SW t1, 0(t0): UV 0 */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x352902c0u, /* ORI t1, t1, 704: x = 704 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 */
        0x3c090100u, /* LUI t1, 0x0100: 15-bit texture page */
        0x35290101u, /* ORI t1, t1, 0x0101: page + UV (1,1) */
        0xad090000u, /* SW t1, 0(t0): UV 1 and texture page */
        0x3c0901c6u, /* LUI t1, 0x01c6: y = 454 */
        0x352902bcu, /* ORI t1, t1, 700: x = 700 */
        0xad090000u, /* SW t1, 0(t0): vertex 2 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u  /* SW t1, 0(t0): UV 2 */
    };
    uint16_t sampled = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 701u, 451u, &sampled) &&
           sampled == 0x4210u;
}

/* Upload a 4-bit indexed texture and its CLUT through CPU GP0 MMIO. */
static bool run_gpu_textured_4bit_clut_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c09a000u, /* LUI t1, 0xa000: upload packed texture word */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c090101u, /* LUI t1, 0x0101: texture origin X=0,Y=257 */
        0xad090000u, /* SW t1, 0(t0): texture origin */
        0x24090001u, /* ADDIU t1, zero, 1: 1x1 transfer */
        0x35290001u, /* ORI t1, t1, 1: width/height = 1 */
        0xad090000u, /* SW t1, 0(t0): texture dimensions */
        0x24090030u, /* ADDIU t1, zero, 0x0030: packed index 3 */
        0xad090000u, /* SW t1, 0(t0): upload packed texel */
        0x3c09a000u, /* LUI t1, 0xa000: upload CLUT entry */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c09001eu, /* LUI t1, 0x001e: CLUT origin X=0,Y=30 */
        0xad090000u, /* SW t1, 0(t0): CLUT origin */
        0x24090001u, /* ADDIU t1, zero, 1: 1x1 transfer */
        0x35290001u, /* ORI t1, t1, 1 */
        0xad090000u, /* SW t1, 0(t0): CLUT dimensions */
        0x24094210u, /* ADDIU t1, zero, 0x4210: CLUT color */
        0xad090000u, /* SW t1, 0(t0): upload CLUT entry */
        0x3c092500u, /* LUI t1, 0x2500: raw textured triangle */
        0xad090000u, /* SW t1, 0(t0): command */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x3529028au, /* ORI t1, t1, 650: x = 650 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 */
        0x3c090780u, /* LUI t1, 0x0780: CLUT Y=30 */
        0x35290101u, /* ORI t1, t1, 0x0101: UV=(1,1) */
        0xad090000u, /* SW t1, 0(t0): UV 0 + CLUT */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x3529028eu, /* ORI t1, t1, 654: x = 654 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 */
        0x3c090010u, /* LUI t1, 0x0010: 4-bit texture page */
        0x35290101u, /* ORI t1, t1, 0x0101: page + UV */
        0xad090000u, /* SW t1, 0(t0): UV 1 and tpage */
        0x3c0901c6u, /* LUI t1, 0x01c6: y = 454 */
        0x3529028au, /* ORI t1, t1, 650: x = 650 */
        0xad090000u, /* SW t1, 0(t0): vertex 2 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u  /* SW t1, 0(t0): UV 2 */
    };
    uint16_t sampled = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 651u, 451u, &sampled) &&
           sampled == 0x4210u;
}


/* Verify indexed 4-bit STP texels blend through all four GP0 modes. */
static bool run_gpu_textured_4bit_clut_semitransparency_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c09a000u, /* LUI t1, 0xa000: upload packed texture word */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c090101u, /* LUI t1, 0x0101: texture origin X=0,Y=257 */
        0xad090000u, /* SW t1, 0(t0): texture origin */
        0x24090001u, /* ADDIU t1, zero, 1: 1x1 transfer */
        0x35290001u, /* ORI t1, t1, 1: width/height = 1 */
        0xad090000u, /* SW t1, 0(t0): texture dimensions */
        0x24090030u, /* ADDIU t1, zero, 0x0030: packed index 3 */
        0xad090000u, /* SW t1, 0(t0): upload packed texel */
        0x3c09a000u, /* LUI t1, 0xa000: upload CLUT entry */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c09001eu, /* LUI t1, 0x001e: CLUT origin X=0,Y=30 */
        0xad090000u, /* SW t1, 0(t0): CLUT origin */
        0x24090001u, /* ADDIU t1, zero, 1: 1x1 transfer */
        0x35290001u, /* ORI t1, t1, 1 */
        0xad090000u, /* SW t1, 0(t0): CLUT dimensions */
        0x24094210u, /* ADDIU t1, zero, 0x4210: CLUT color */
        0xad090000u, /* SW t1, 0(t0): upload CLUT entry */
        0x3c092500u, /* LUI t1, 0x2500: raw textured triangle */
        0xad090000u, /* SW t1, 0(t0): command */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x3529028au, /* ORI t1, t1, 650: x = 650 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 */
        0x3c090780u, /* LUI t1, 0x0780: CLUT Y=30 */
        0x35290101u, /* ORI t1, t1, 0x0101: UV=(1,1) */
        0xad090000u, /* SW t1, 0(t0): UV 0 + CLUT */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x3529028eu, /* ORI t1, t1, 654: x = 654 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 */
        0x3c090010u, /* LUI t1, 0x0010: 4-bit texture page */
        0x35290101u, /* ORI t1, t1, 0x0101: page + UV */
        0xad090000u, /* SW t1, 0(t0): UV 1 and tpage */
        0x3c0901c6u, /* LUI t1, 0x01c6: y = 454 */
        0x3529028au, /* ORI t1, t1, 650: x = 650 */
        0xad090000u, /* SW t1, 0(t0): vertex 2 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u  /* SW t1, 0(t0): UV 2 */
    };
    static const uint16_t expected[4] = {0x2117u, 0x421fu, 0x000fu, 0x109fu};
    uint32_t patched[sizeof(program) / sizeof(program[0])];
    uint16_t sampled = 0u;

    for (unsigned mode = 0u; mode < 4u; ++mode) {
        for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i)
            patched[i] = program[i];
        patched[18] = 0x2409c210u; /* STP-set palette color */
        patched[20] = 0x3c092700u; /* semi-transparent raw textured triangle */
        patched[31] = 0x3c090010u | (mode << 5u); /* texture blend mode */
        psx_machine_reset(&psx_machine);
        psx_vram[451u * PSX_GPU_VRAM_WIDTH + 651u] = 0x001fu;
        for (size_t i = 0u; i < sizeof(patched) / sizeof(patched[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), patched[i]))
            return false;
    }
        psx_machine.cpu.pc = 0u;
        psx_machine.cpu.next_pc = 4u;
        for (size_t i = 0u; i < sizeof(patched) / sizeof(patched[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

        if (!psx_gpu_vram_read(&psx_machine.gpu, 651u, 451u, &sampled) ||
            sampled != expected[mode])
            return false;
    }
    return true;
}

/* Upload an 8-bit indexed texture and its CLUT through CPU GP0 MMIO. */
static bool run_gpu_textured_8bit_clut_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c09a000u, /* LUI t1, 0xa000: upload packed texture word */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c090101u, /* LUI t1, 0x0101: texture origin X=0,Y=257 */
        0xad090000u, /* SW t1, 0(t0): texture origin */
        0x24090001u, /* ADDIU t1, zero, 1: 1x1 transfer */
        0x35290001u, /* ORI t1, t1, 1 */
        0xad090000u, /* SW t1, 0(t0): texture dimensions */
        0x24090500u, /* ADDIU t1, zero, 0x0500: byte index 5 at U=1 */
        0xad090000u, /* SW t1, 0(t0): upload packed texel */
        0x3c09a000u, /* LUI t1, 0xa000: upload six CLUT entries */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c09001eu, /* LUI t1, 0x001e: CLUT origin X=0,Y=30 */
        0xad090000u, /* SW t1, 0(t0): CLUT origin */
        0x24090006u, /* ADDIU t1, zero, 6: width=6 */
        0x35290001u, /* ORI t1, t1, 1: height=1 */
        0xad090000u, /* SW t1, 0(t0): CLUT dimensions */
        0xad000000u, /* SW zero, 0(t0): CLUT entries 0,1 */
        0xad000000u, /* SW zero, 0(t0): CLUT entries 2,3 */
        0x3c096318u, /* LUI t1, 0x6318: entry 5 in upper halfword */
        0xad090000u, /* SW t1, 0(t0): CLUT entries 4,5 */
        0x3c092500u, /* LUI t1, 0x2500: raw textured triangle */
        0xad090000u, /* SW t1, 0(t0): command */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x352902eeu, /* ORI t1, t1, 750: x = 750 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 */
        0x3c090780u, /* LUI t1, 0x0780: CLUT Y=30 */
        0x35290101u, /* ORI t1, t1, 0x0101: UV=(1,1) */
        0xad090000u, /* SW t1, 0(t0): UV 0 + CLUT */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x352902f2u, /* ORI t1, t1, 754: x = 754 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 */
        0x3c090080u, /* LUI t1, 0x0080: 8-bit texture page */
        0x35290101u, /* ORI t1, t1, 0x0101: page + UV */
        0xad090000u, /* SW t1, 0(t0): UV 1 and tpage */
        0x3c0901c6u, /* LUI t1, 0x01c6: y = 454 */
        0x352902eeu, /* ORI t1, t1, 750: x = 750 */
        0xad090000u, /* SW t1, 0(t0): vertex 2 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u  /* SW t1, 0(t0): UV 2 */
    };
    uint16_t sampled = 0u;

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 751u, 451u, &sampled) &&
           sampled == 0x6318u;
}


/* Verify indexed 8-bit STP texels blend through all four GP0 modes. */
static bool run_gpu_textured_8bit_clut_semitransparency_mmio_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c09a000u, /* LUI t1, 0xa000: upload packed texture word */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c090101u, /* LUI t1, 0x0101: texture origin X=0,Y=257 */
        0xad090000u, /* SW t1, 0(t0): texture origin */
        0x24090001u, /* ADDIU t1, zero, 1: 1x1 transfer */
        0x35290001u, /* ORI t1, t1, 1 */
        0xad090000u, /* SW t1, 0(t0): texture dimensions */
        0x24090500u, /* ADDIU t1, zero, 0x0500: byte index 5 at U=1 */
        0xad090000u, /* SW t1, 0(t0): upload packed texel */
        0x3c09a000u, /* LUI t1, 0xa000: upload six CLUT entries */
        0xad090000u, /* SW t1, 0(t0): GP0(A0h) */
        0x3c09001eu, /* LUI t1, 0x001e: CLUT origin X=0,Y=30 */
        0xad090000u, /* SW t1, 0(t0): CLUT origin */
        0x24090006u, /* ADDIU t1, zero, 6: width=6 */
        0x35290001u, /* ORI t1, t1, 1: height=1 */
        0xad090000u, /* SW t1, 0(t0): CLUT dimensions */
        0xad000000u, /* SW zero, 0(t0): CLUT entries 0,1 */
        0xad000000u, /* SW zero, 0(t0): CLUT entries 2,3 */
        0x3c096318u, /* LUI t1, 0x6318: entry 5 in upper halfword */
        0xad090000u, /* SW t1, 0(t0): CLUT entries 4,5 */
        0x3c092500u, /* LUI t1, 0x2500: raw textured triangle */
        0xad090000u, /* SW t1, 0(t0): command */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x352902eeu, /* ORI t1, t1, 750: x = 750 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 */
        0x3c090780u, /* LUI t1, 0x0780: CLUT Y=30 */
        0x35290101u, /* ORI t1, t1, 0x0101: UV=(1,1) */
        0xad090000u, /* SW t1, 0(t0): UV 0 + CLUT */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x352902f2u, /* ORI t1, t1, 754: x = 754 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 */
        0x3c090080u, /* LUI t1, 0x0080: 8-bit texture page */
        0x35290101u, /* ORI t1, t1, 0x0101: page + UV */
        0xad090000u, /* SW t1, 0(t0): UV 1 and tpage */
        0x3c0901c6u, /* LUI t1, 0x01c6: y = 454 */
        0x352902eeu, /* ORI t1, t1, 750: x = 750 */
        0xad090000u, /* SW t1, 0(t0): vertex 2 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u  /* SW t1, 0(t0): UV 2 */
    };
    static const uint16_t expected[4] = {0x3defu, 0x7fffu, 0x0000u, 0x1ce7u};
    uint32_t patched[sizeof(program) / sizeof(program[0])];
    uint16_t sampled = 0u;

    for (unsigned mode = 0u; mode < 4u; ++mode) {
        for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i)
            patched[i] = program[i];
        patched[20] = 0x3c09ffffu; /* STP-set white palette entry 5 */
        patched[22] = 0x3c092700u; /* semi-transparent textured triangle */
        patched[30] = 0x3c090080u | (mode << 5u); /* 8-bit page + blend mode */
        psx_machine_reset(&psx_machine);
        psx_vram[451u * PSX_GPU_VRAM_WIDTH + 751u] = 0x001fu;
        for (size_t i = 0u; i < sizeof(patched) / sizeof(patched[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), patched[i]))
            return false;
    }
        psx_machine.cpu.pc = 0u;
        psx_machine.cpu.next_pc = 4u;
        for (size_t i = 0u; i < sizeof(patched) / sizeof(patched[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

        if (!psx_gpu_vram_read(&psx_machine.gpu, 751u, 451u, &sampled) ||
            sampled != expected[mode])
            return false;
    }
    return true;
}

/* Exercise all four textured-triangle semi-transparency blend modes via CPU GP0. */
static bool run_gpu_textured_semitransparency_mmio_smoke_test(void)
{
    static const uint16_t expected[4] = {
        0x3defu, /* (B + F) / 2 */
        0x7fffu, /* B + F, saturated */
        0x0000u, /* B - F, clamped */
        0x1ce7u  /* B + F / 4 */
    };
    static const uint32_t base_program[] = {
        0x3c081f80u, /* LUI t0, 0x1f80 */
        0x35081810u, /* ORI t0, t0, 0x1810: GP0 */
        0x3c092700u, /* LUI t1, 0x2700: raw semi-transparent textured triangle */
        0xad090000u, /* SW t1, 0(t0): command */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x35290320u, /* ORI t1, t1, 800: x = 800 */
        0xad090000u, /* SW t1, 0(t0): vertex 0 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u, /* SW t1, 0(t0): UV 0 */
        0x3c0901c2u, /* LUI t1, 0x01c2: y = 450 */
        0x35290324u, /* ORI t1, t1, 804: x = 804 */
        0xad090000u, /* SW t1, 0(t0): vertex 1 */
        0x3c090100u, /* LUI t1, 0x0100: mode bits patched per iteration */
        0x35290101u, /* ORI t1, t1, 0x0101: tpage + UV */
        0xad090000u, /* SW t1, 0(t0): UV 1 and tpage */
        0x3c0901c6u, /* LUI t1, 0x01c6: y = 454 */
        0x35290320u, /* ORI t1, t1, 800: x = 800 */
        0xad090000u, /* SW t1, 0(t0): vertex 2 */
        0x24090101u, /* ADDIU t1, zero, 0x0101: UV (1,1) */
        0xad090000u  /* SW t1, 0(t0): UV 2 */
    };
    uint32_t program[sizeof(base_program) / sizeof(base_program[0])];
    uint16_t sampled = 0u;

    for (unsigned mode = 0u; mode < 4u; ++mode) {
        for (size_t i = 0u; i < sizeof(base_program) / sizeof(base_program[0]); ++i)
            program[i] = base_program[i];
        program[12] = 0x3c090100u | (mode << 5u);

        psx_machine_reset(&psx_machine);
        /* STP-set white texel over black: each blend mode has a distinct result. */
        psx_vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0xffffu;
        psx_vram[451u * PSX_GPU_VRAM_WIDTH + 801u] = 0u;
        for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
            if (!psx_memory_write32(&psx_machine.memory,
                                    (uint32_t)(i * sizeof(uint32_t)), program[i]))
                return false;
        }
        psx_machine.cpu.pc = 0u;
        psx_machine.cpu.next_pc = 4u;
        for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
            if (!psx_machine_step(&psx_machine)) return false;
        }
        if (!psx_gpu_vram_read(&psx_machine.gpu, 801u, 451u, &sampled) ||
            sampled != expected[mode])
            return false;
    }
    return true;
}

/* Execute a two-packet GPU DMA linked list through CPU MMIO. */
static bool run_gpu_dma_linked_list_smoke_test(void)
{
    static const uint32_t program[] = {
        0x3c0a1f80u, /* LUI t2, 0x1f80 */
        0x354a1814u, /* ORI t2, t2, 0x1814: GP1 */
        0x3c090400u, /* LUI t1, 0x0400 */
        0x35290002u, /* ORI t1, t1, 2: RAM-to-GP0 DMA direction */
        0xad490000u, /* SW t1, 0(t2): GP1(04h) */
        0x3c0b1f80u, /* LUI t3, 0x1f80 */
        0x356b1080u, /* ORI t3, t3, 0x1080: DMA channel registers */
        0x24090200u, /* ADDIU t1, zero, 0x200: list head */
        0xad690020u, /* SW t1, 0x20(t3): channel 2 MADR */
        0x3c0c1f80u, /* LUI t4, 0x1f80 */
        0x358c10f0u, /* ORI t4, t4, 0x10f0: DPCR */
        0x24090800u, /* ADDIU t1, zero, 0x0800: enable channel 2 */
        0xad890000u, /* SW t1, 0(t4): DPCR */
        0x3c091100u, /* LUI t1, 0x1100 */
        0x35290401u, /* ORI t1, t1, 0x0401: START, sync=2, RAM-to-GP0 */
        0xad690028u  /* SW t1, 0x28(t3): launch linked-list DMA */
    };
    uint16_t pixel = 0u;
    uint32_t dicr = 0u;
    uint32_t chcr = 0u;
    uint32_t madr = 0u;
    uint16_t irq_status = 0u;

    psx_machine_reset(&psx_machine);
    /* Packet 1: two GP0 words, then packet 2 at 0x220. */
    if (!psx_memory_write32(&psx_machine.memory, 0x200u, 0x02000220u) ||
        !psx_memory_write32(&psx_machine.memory, 0x204u, 0x020000ffu) ||
        !psx_memory_write32(&psx_machine.memory, 0x208u, 0x0000281eu) ||
        /* Packet 2: one GP0 word, then the 24-bit end marker. */
        !psx_memory_write32(&psx_machine.memory, 0x220u, 0x01ffffffu) ||
        !psx_memory_write32(&psx_machine.memory, 0x224u, 0x00010003u))
        return false;

    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }
    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_machine_step(&psx_machine)) return false;
    }

    return psx_gpu_vram_read(&psx_machine.gpu, 30u, 40u, &pixel) &&
           pixel == 0x001fu &&
           psx_gpu_vram_read(&psx_machine.gpu, 31u, 40u, &pixel) &&
           pixel == 0x001fu &&
           psx_gpu_vram_read(&psx_machine.gpu, 32u, 40u, &pixel) &&
           pixel == 0x001fu &&
           psx_dma_linked_list_headers_read(&psx_machine.dma) == 2u &&
           psx_dma_linked_list_words_transferred(&psx_machine.dma) == 3u &&
           psx_dma_data_words_transferred(&psx_machine.dma) == 3u &&
           psx_bus_read32(&psx_machine.bus, 0x1f8010a8u, &chcr) &&
           (chcr & (1u << 24u)) == 0u &&
           psx_bus_read32(&psx_machine.bus, 0x1f8010a0u, &madr) &&
           madr == 0x00ffffffu &&
           psx_bus_read32(&psx_machine.bus, 0x1f8010f4u, &dicr) &&
           (dicr & (1u << 26u)) != 0u &&
           psx_bus_read16(&psx_machine.bus, 0x1f801070u, &irq_status) &&
           (irq_status & (1u << 3u)) != 0u;
}

/* Run a small PS1 program through the shared CPU/device scheduler. */
static bool run_machine_loop_smoke_test(void)
{
    static const uint32_t program[] = {
        0x24080000u, /* ADDIU t0, zero, 0 */
        0x24090010u, /* ADDIU t1, zero, 16 */
        0x25080001u, /* loop: ADDIU t0, t0, 1 */
        0x1509fffeu, /* BNE t0, t1, loop */
        0x00000000u, /* branch delay slot: NOP */
        0x240a002au  /* ADDIU t2, zero, 42 */
    };

    psx_machine_reset(&psx_machine);
    for (size_t i = 0u; i < sizeof(program) / sizeof(program[0]); ++i) {
        if (!psx_memory_write32(&psx_machine.memory,
                                (uint32_t)(i * sizeof(uint32_t)), program[i]))
            return false;
    }

    psx_machine.cpu.pc = 0u;
    psx_machine.cpu.next_pc = 4u;
    for (unsigned step = 0u; step < 64u; ++step) {
        if (!psx_machine_step(&psx_machine)) return false;
        if (psx_cpu_read_gpr(&psx_machine.cpu, 10u) == 42u)
            return psx_cpu_read_gpr(&psx_machine.cpu, 8u) == 16u &&
                   psx_machine.cpu.pc == 24u;
    }
    return false;
}

/* Configure a small, known PS1 video mode and draw a diagnostic scene
 * through GP0. The Dreamcast frontend then scans the PS1 VRAM into its PVR
 * framebuffer; this exercises the actual GPU display origin and scanout path.
 */
static bool prepare_gpu_display_demo(void)
{
    uint16_t pixel = 0u;

    psx_machine_reset(&psx_machine);

    /* 320x240 NTSC, 15-bit output, display origin at VRAM (0,0). */
    if (!psx_gpu_gp1_write(&psx_machine.gpu, 0x05000000u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x060c0200u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x07040010u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x08000001u) ||
        !psx_gpu_gp1_write(&psx_machine.gpu, 0x03000000u))
        return false;

    /* Clear the visible 320x240 area to black using a real GP0 fill command. */
    if (!psx_gpu_gp0_write(&psx_machine.gpu, 0x02000000u) ||
        !psx_gpu_gp0_write(&psx_machine.gpu, 0x00000000u) ||
        !psx_gpu_gp0_write(&psx_machine.gpu, 0x00f00140u))
        return false;

    /* Draw a red flat-shaded triangle using the same GP0 path as the tests. */
    if (!psx_gpu_gp0_write(&psx_machine.gpu, 0x200000ffu) ||
        !psx_gpu_gp0_write(&psx_machine.gpu, 0x00640064u) ||
        !psx_gpu_gp0_write(&psx_machine.gpu, 0x00680064u) ||
        !psx_gpu_gp0_write(&psx_machine.gpu, 0x00640068u))
        return false;

    return psx_gpu_vram_read(&psx_machine.gpu, 101u, 101u, &pixel) &&
           pixel == 0x001fu;
}

/* Convert the PS1 display region into the current Dreamcast RGB565 framebuffer. */
static bool present_gpu_display_frame(void)
{
    if (!vram_s) return false;
    if (!psx_gpu_scanout_rgb565(&psx_machine.gpu, 320u, 240u,
                                vram_s, 320u))
        return false;
    vid_waitvbl();
    return true;
}

/* A small GP0 rectangle is moved with the Dreamcast D-pad. This is a
 * frontend integration check: Maple input -> PS1 GPU command -> PS1 VRAM
 * scanout -> Dreamcast framebuffer. It is not yet a PS1 game input path.
 */
static bool draw_demo_cursor(unsigned x, unsigned y, uint32_t color)
{
    return psx_gpu_gp0_write(&psx_machine.gpu, 0x02000000u | (color & 0x00ffffffu)) &&
           psx_gpu_gp0_write(&psx_machine.gpu, (y << 16u) | x) &&
           psx_gpu_gp0_write(&psx_machine.gpu, (24u << 16u) | 32u);
}

/* Translate Maple controller buttons into the active-low PS1 digital
 * pad bitfield used by SIO0. The mapping follows the usual face-button
 * convention: A=Cross, B=Circle, X=Square, Y=Triangle.
 */
static uint16_t map_dreamcast_controller(const cont_state_t *state)
{
    uint16_t buttons = 0xffffu;
    if (!state) return buttons;

    if (state->buttons & CONT_C) buttons &= (uint16_t)~(1u << 0u);
    if (state->buttons & CONT_START) buttons &= (uint16_t)~(1u << 3u);
    if (state->buttons & CONT_DPAD_UP) buttons &= (uint16_t)~(1u << 4u);
    if (state->buttons & CONT_DPAD_RIGHT) buttons &= (uint16_t)~(1u << 5u);
    if (state->buttons & CONT_DPAD_DOWN) buttons &= (uint16_t)~(1u << 6u);
    if (state->buttons & CONT_DPAD_LEFT) buttons &= (uint16_t)~(1u << 7u);
    if (state->ltrig > 127) buttons &= (uint16_t)~(1u << 8u);
    if (state->rtrig > 127) buttons &= (uint16_t)~(1u << 9u);
    if (state->buttons & CONT_Y) buttons &= (uint16_t)~(1u << 12u);
    if (state->buttons & CONT_B) buttons &= (uint16_t)~(1u << 13u);
    if (state->buttons & CONT_A) buttons &= (uint16_t)~(1u << 14u);
    if (state->buttons & CONT_X) buttons &= (uint16_t)~(1u << 15u);
    return buttons;
}

/* KallistiOS reports joystick axes as signed values (-128..127).
 * DualShock axes are unsigned, centered at 0x80. Clamp defensively so
 * third-party controllers with out-of-range reports cannot wrap.
 */
static uint8_t map_dreamcast_axis(int axis)
{
    int value = axis + 128;
    if (value < 0) value = 0;
    if (value > 255) value = 255;
    return (uint8_t)value;
}

static void set_neutral_dualshock_input(void)
{
    psx_sio0_set_buttons(&psx_machine.sio, 0xffffu);
    psx_sio0_set_analog_state(&psx_machine.sio, true,
                              0x80u, 0x80u, 0x80u, 0x80u);
}

/* BIOS execution uses Maple input without drawing the diagnostic
 * cursor over the game's framebuffer.
 */
static bool update_ps1_controller_input(maple_device_t **controller)
{
    cont_state_t *state;
    if (!controller) return false;
    if (!*controller)
        *controller = maple_enum_type(0u, MAPLE_FUNC_CONTROLLER);
    if (!*controller) {
        set_neutral_dualshock_input();
        return true;
    }
    state = (cont_state_t *)maple_dev_status(*controller);
    if (!state) {
        *controller = NULL;
        set_neutral_dualshock_input();
        return true;
    }

    psx_sio0_set_buttons(&psx_machine.sio,
                         map_dreamcast_controller(state));
    psx_sio0_set_analog_state(&psx_machine.sio, true,
                              0x80u, 0x80u,
                              map_dreamcast_axis(state->joyx),
                              map_dreamcast_axis(state->joyy));
    return true;
}

static bool update_demo_controller(maple_device_t **controller,
                                   unsigned *cursor_x, unsigned *cursor_y)
{
    cont_state_t *state;
    unsigned next_x, next_y;

    if (!controller || !cursor_x || !cursor_y) return false;
    if (!*controller)
        *controller = maple_enum_type(0u, MAPLE_FUNC_CONTROLLER);
    if (!*controller) {
        set_neutral_dualshock_input();
        return true;
    }
    state = (cont_state_t *)maple_dev_status(*controller);
    if (!state) {
        *controller = NULL;
        set_neutral_dualshock_input();
        return true;
    }

    psx_sio0_set_buttons(&psx_machine.sio,
                         map_dreamcast_controller(state));
    /* Dreamcast has one physical stick: map it to the DualShock left stick.
     * Keep the right stick centered; analog triggers remain mapped to L2/R2.
     */
    psx_sio0_set_analog_state(&psx_machine.sio, true,
                              0x80u, 0x80u,
                              map_dreamcast_axis(state->joyx),
                              map_dreamcast_axis(state->joyy));

    next_x = *cursor_x;
    next_y = *cursor_y;
    if (state->buttons & CONT_DPAD_LEFT) {
        if (next_x >= 16u) next_x -= 16u;
    }
    if (state->buttons & CONT_DPAD_RIGHT) {
        if (next_x <= 272u) next_x += 16u;
    }
    if (state->buttons & CONT_DPAD_UP) {
        if (next_y >= 8u) next_y -= 8u;
    }
    if (state->buttons & CONT_DPAD_DOWN) {
        if (next_y <= 208u) next_y += 8u;
    }

    if (next_x == *cursor_x && next_y == *cursor_y) return true;

    if (!draw_demo_cursor(*cursor_x, *cursor_y, 0x00000000u) ||
        !draw_demo_cursor(next_x, next_y, 0x0000ffffu))
        return false;

    *cursor_x = next_x;
    *cursor_y = next_y;
    return present_gpu_display_frame();
}

static bool run_sio0_digital_pad_smoke_test(void)
{
    uint8_t received = 0u;
    const uint16_t test_buttons = 0xffefu; /* Up pressed, all others released. */

    psx_sio0_set_buttons(&psx_machine.sio, test_buttons);
    if (!psx_bus_write16(&psx_machine.bus, PSX_SIO0_BASE_ADDR + 0x0au,
                         0x0003u))
        return false;

#define SIO0_SEND_EXPECT(sent_, expected_, ack_) do { \
        if (!psx_bus_write8(&psx_machine.bus, PSX_SIO0_BASE_ADDR, (sent_)) || \
            !psx_machine_advance_system_cycles(&psx_machine, 1088u) || \
            !psx_bus_read8(&psx_machine.bus, PSX_SIO0_BASE_ADDR, &received) || \
            received != (expected_)) return false; \
        if ((ack_) != psx_machine.sio.irq_pending) return false; \
        if (ack_) { \
            if ((psx_irq_read_stat(&psx_machine.irq) & (1u << 7u)) == 0u || \
                !psx_bus_write16(&psx_machine.bus, \
                    PSX_SIO0_BASE_ADDR + 0x0au, 0x0013u)) return false; \
        } \
    } while (0)

    SIO0_SEND_EXPECT(0x01u, 0xffu, true);
    SIO0_SEND_EXPECT(0x42u, 0x41u, true);
    SIO0_SEND_EXPECT(0x00u, 0x5au, true);
    SIO0_SEND_EXPECT(0x00u, 0xefu, true);
    SIO0_SEND_EXPECT(0x00u, 0xffu, false);

#undef SIO0_SEND_EXPECT

    if (!psx_bus_write16(&psx_machine.bus, PSX_SIO0_BASE_ADDR + 0x0au,
                         0x0001u))
        return false;
    psx_irq_write_stat(&psx_machine.irq, (uint16_t)~(1u << 7u));
    psx_machine_refresh_interrupts(&psx_machine);

    /* SIO timing advanced the machine clock; clear diagnostic silence frames
     * so the AICA tone prefill starts with a clean PCM queue. */
    psx_audio_buffer_reset(&psx_machine.audio_output);
    psx_machine.spu_audio_cycle_phase = 0u;
    psx_sio0_set_buttons(&psx_machine.sio, 0xffffu);
    return true;
}

/* Configure a looping ADPCM voice in the emulated PS1 SPU. */
static bool prepare_spu_audio_demo(void)
{
    static const uint8_t adpcm_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {
        0x00u, 0x07u, 0x10u, 0x53u, 0x76u, 0x67u, 0x35u, 0x01u,
        0xdfu, 0xabu, 0x89u, 0x98u, 0xbau, 0xfdu, 0x10u, 0x35u
    };
    for (size_t i = 0u; i < sizeof(adpcm_block); ++i)
        psx_machine.spu.ram[0x1000u + i] = adpcm_block[i];

    if (!psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + 0x000u, 0x3fffu) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + 0x002u, 0x3fffu) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + 0x004u, 0x1000u) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0200u) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + 0x008u, 0x000fu) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + 0x00au, 0x0000u) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET, 0x8000u) ||
        !psx_spu_write16(&psx_machine.spu, PSX_SPU_BASE_ADDR + PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u))
        return false;
    return psx_spu_active_voice_mask(&psx_machine.spu) == 1u;
}

int main(int argc, char **argv)
{
    uint32_t ticks_since_report = 0u;
    uint32_t input_poll_ticks = 0u;
    unsigned demo_cursor_x = 144u;
    unsigned demo_cursor_y = 104u;
    maple_device_t *controller = NULL;
    size_t prefill_remaining = PSX_AUDIO_BUFFER_CAPACITY_FRAMES;
    bool bios_loaded = false;
    bool ps1_program_loaded = false;

    (void)argc;
    (void)argv;

    /* Initialize the final framebuffer mode before the fb debug console.
     * KOS snapshots vid_mode dimensions when dbgio_dev_select("fb") runs.
     * Selecting fb first leaves its 640x480 default geometry stale after the
     * later 320x240 mode switch, so console writes can address the wrong rows.
     */
    vid_set_mode(DM_320x240, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DreamPSX AICA audio smoke test\n");
    printf("Expected output: emulated PS1 SPU ADPCM voice\n");

    printf("\n[STAGE] PS1 machine initialization\n");
    if (!psx_machine_init(&psx_machine, psx_ram, sizeof(psx_ram),
                          psx_bios, sizeof(psx_bios), psx_vram,
                          PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT)) {
        printf("ERROR: complete PS1 machine initialization failed\n");
        return 1;
    }
    printf("PS1 machine core initialized (CPU, GPU, DMA, CD-ROM, SPU)\n");

    printf("\n[STAGE] CPU smoke test\n");
    if (!run_cpu_smoke_test()) {
        printf("ERROR: R3000A CPU execution smoke test failed\n");
        return 1;
    }
    printf("R3000A CPU smoke test passed (ADDIU result = 42)\n");

    printf("\n[STAGE] BIOS reset-vector test\n");
    if (!run_bios_reset_vector_smoke_test()) {
        printf("ERROR: PS1 BIOS reset-vector smoke test failed\n");
        return 1;
    }
    printf("PS1 BIOS reset-vector smoke test passed (BFC00000)\n");

    printf("\n[STAGE] branch delay test\n");
    if (!run_branch_delay_smoke_test()) {
        printf("ERROR: R3000A branch delay-slot smoke test failed\n");
        return 1;
    }
    printf("R3000A branch delay-slot smoke test passed\n");

    printf("\n[STAGE] machine loop test\n");
    if (!run_machine_loop_smoke_test()) {
        printf("ERROR: PS1 machine loop smoke test failed\n");
        return 1;
    }
    printf("PS1 machine loop smoke test passed (16 loop iterations)\n");

    printf("\n[STAGE] RAM bus test\n");
    if (!run_ram_bus_smoke_test()) {
        printf("ERROR: PS1 RAM bus SW/LW smoke test failed\n");
        return 1;
    }
    printf("PS1 RAM bus smoke test passed (SW/LW + load delay)\n");

    printf("\n[STAGE] GPU MMIO test\n");
    if (!run_gpu_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU MMIO smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU MMIO smoke test passed (CPU GP0 fill)\\n");

    printf("\n[STAGE] GPU VRAM round-trip\n");
    if (!run_gpu_vram_roundtrip_smoke_test()) {
        printf("ERROR: PS1 GPU VRAM upload/readback smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU VRAM round-trip passed (3 pixels, GPUREAD packing and DMA status)\\n");

    printf("\n[STAGE] GPU linked-list DMA\n");
    if (!run_gpu_dma_linked_list_smoke_test()) {
        printf("ERROR: PS1 GPU linked-list DMA smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU linked-list DMA passed (2 packets, 3 GP0 words)\\n");

    printf("\n[STAGE] GPU triangle rasterization\n");
    if (!run_gpu_triangle_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU triangle CPU-MMIO smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU triangle MMIO passed (rasterized red triangle)\\n");

    printf("\n[STAGE] GPU Gouraud triangle\n");
    if (!run_gpu_gouraud_triangle_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU Gouraud triangle MMIO smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU Gouraud triangle MMIO passed (RGB interpolation)\\n");

    printf("\n[STAGE] GPU textured triangle\n");
    if (!run_gpu_textured_triangle_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU textured triangle MMIO smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU textured triangle MMIO passed (15-bit VRAM texture)\\n");

    printf("\n[STAGE] GPU 4-bit texture\n");
    if (!run_gpu_textured_4bit_clut_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU 4-bit texture/CLUT CPU-MMIO smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU 4-bit texture/CLUT MMIO passed (GP0 uploads + indexed sampling)\\n");

    printf("\n[STAGE] GPU 4-bit transparency\n");
    if (!run_gpu_textured_4bit_clut_semitransparency_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU 4-bit CLUT semi-transparency MMIO test failed\\n");
        return 1;
    }
    printf("PS1 GPU 4-bit CLUT semi-transparency passed (four blend modes)\\n");

    printf("\n[STAGE] GPU 8-bit texture\n");
    if (!run_gpu_textured_8bit_clut_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU 8-bit texture/CLUT CPU-MMIO smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU 8-bit texture/CLUT MMIO passed (GP0 uploads + indexed sampling)\\n");

    printf("\n[STAGE] GPU 8-bit transparency\n");
    if (!run_gpu_textured_8bit_clut_semitransparency_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU 8-bit CLUT semi-transparency MMIO test failed\\n");
        return 1;
    }
    printf("PS1 GPU 8-bit CLUT semi-transparency passed (four blend modes)\\n");

    printf("\n[STAGE] GPU texture transparency\n");
    if (!run_gpu_textured_semitransparency_mmio_smoke_test()) {
        printf("ERROR: PS1 GPU textured semi-transparency MMIO smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU textured semi-transparency MMIO passed (all four blend modes)\\n");

    printf("\n[STAGE] GPU manual DMA\n");
    if (!run_gpu_dma_manual_smoke_test()) {
        printf("ERROR: PS1 GPU manual DMA smoke test failed\\n");
        return 1;
    }
    printf("PS1 GPU manual DMA passed (2 words, 3 VRAM pixels, completion IRQ)\\n");

    printf("\n[STAGE] GPU display setup\n");
    if (!prepare_gpu_display_demo()) {
        printf("ERROR: PS1 GPU display demo setup failed\\n");
        return 1;
    }
    printf("\n[STAGE] GPU framebuffer presentation\n");
    if (!present_gpu_display_frame()) {
        printf("ERROR: PS1 GPU to Dreamcast framebuffer scanout failed\\n");
        return 1;
    }
    printf("VIDEO: PS1 320x240 VRAM scanout presented in Dreamcast RGB565 framebuffer\\n");

    printf("\n[STAGE] SIO0 controller test\n");
    if (!run_sio0_digital_pad_smoke_test()) {
        printf("ERROR: timed PS1 SIO0 digital-pad smoke test failed\\n");
        return 1;
    }
    printf("INPUT: timed SIO0 digital-pad exchange and IRQ7 passed\\n");

    bios_loaded = load_psx_bios_from_disc();
    if (bios_loaded) {
        /* Diagnostics use a synthetic BIOS opcode. Replace it only after
         * every destructive smoke test has completed.
         */
        psx_machine_reset(&psx_machine);
        printf("BIOS: user BIOS loaded; starting at the PS1 reset vector\n");
        (void)mount_psx_game_disc();
        ps1_program_loaded = true;
    } else {
        printf("BIOS: no usable /cd/PSXBIOS.BIN found\n");
        ps1_program_loaded = boot_psx_program_from_disc();
        if (!ps1_program_loaded) {
            printf("DISC: no bootable PS-X EXE found; staying in diagnostic mode\n");
        }
        /* Keep the AICA bridge audible while the BIOS-less homebrew program
         * runs, using a real looping voice in the emulated PS1 SPU. */
        if (!prepare_spu_audio_demo()) {
            printf("ERROR: PS1 SPU voice setup failed\n");
            return 1;
        }
        printf("SPU: looping ADPCM diagnostic voice keyed on\n");
    }

    printf("\n[STAGE] audio queue initialization\n");
    if (!psx_dreamcast_audio_stream_init(&audio_stream,
                                          &psx_machine.audio_output)) {
        printf("ERROR: audio queue initialization failed\n");
        return 1;
    }

    /* Prime the PCM queue before snd_stream_start() requests its first block. */
    while (prefill_remaining != 0u) {
        size_t frames = prefill_remaining;
        if (frames > AUDIO_FRAMES_PER_TICK) frames = AUDIO_FRAMES_PER_TICK;
    printf("\n[STAGE] PS1 clock and audio prefill\n");
        if (!psx_machine_advance_system_cycles(&psx_machine,
                (uint32_t)(frames * 768u))) {
            printf("ERROR: PS1 SPU clock/prefill failed\n");
            return 1;
        }
        prefill_remaining -= frames;
    }

    printf("\n[STAGE] AICA audio backend start\n");
    if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) {
        printf("ERROR: audio backend initialization failed\n");
        return 1;
    }

    printf("AICA stream started: 44100 Hz, 16-bit stereo\n");
    printf("PCM prefill: %u frames (about 93 ms)\n",
           (unsigned)PSX_AUDIO_BUFFER_CAPACITY_FRAMES);

    controller = maple_enum_type(0u, MAPLE_FUNC_CONTROLLER);
    if (controller)
        printf("INPUT: Dreamcast controller detected; D-pad moves the GPU test square; buttons feed PS1 SIO0\n");
    else
        printf("INPUT: no Dreamcast controller detected; video demo remains static\n");

    for (;;) {
        if (ps1_program_loaded) {
            /* Execute the emulated R3000A rather than merely advancing devices.
             * The first pass is cycle-budgeted; CD image streaming and more
             * detailed instruction timing remain future integration work.
             */
            const uint64_t target_cycles =
                psx_machine.elapsed_system_cycles +
                PSX_MASTER_CYCLES_PER_10MS;
            while (psx_machine.elapsed_system_cycles < target_cycles) {
                if (!psx_machine_step(&psx_machine)) {
                    /* Capture guest CPU state before leaving the KOS loop. */
                    printf("ERROR: PS1 CPU execution failed\n");
                    printf("PS1 CPU: PC=%08lx NEXT=%08lx FAULT=%08lx\n",
                           (unsigned long)psx_machine.cpu.pc,
                           (unsigned long)psx_machine.cpu.next_pc,
                           (unsigned long)psx_machine.cpu.fault_address);
                    printf("PS1 COP0: STATUS=%08lx CAUSE=%08lx EPC=%08lx BADVADDR=%08lx\n",
                           (unsigned long)psx_machine.cop0_status,
                           (unsigned long)psx_machine.cop0_cause,
                           (unsigned long)psx_machine.cop0_epc,
                           (unsigned long)psx_machine.cop0_badvaddr);
                    printf("PS1 DMA: ACTIVE=%02lx QUEUED=%02lx CDIRQ=%u\n",
                           (unsigned long)psx_dma_active_mask(&psx_machine.dma),
                           (unsigned long)psx_dma_queued_mask(&psx_machine.dma),
                           (unsigned)psx_cdrom_irq_output(&psx_machine.cdrom));
                    psx_kos_audio_backend_stop(&audio_backend);
                    return 1;
                }
            }
        } else if (!psx_machine_advance_system_cycles(&psx_machine,
                       PSX_MASTER_CYCLES_PER_10MS)) {
            printf("ERROR: PS1 machine/SPU clock advance failed\n");
            psx_kos_audio_backend_stop(&audio_backend);
            return 1;
        }

        if (ps1_program_loaded && !present_gpu_display_frame()) {
            printf("ERROR: PS1 GPU framebuffer presentation failed\\n");
            psx_kos_audio_backend_stop(&audio_backend);
            return 1;
        }

        if (!psx_kos_audio_backend_poll(&audio_backend)) {
            printf("ERROR: AICA stream poll failed\n");
            psx_kos_audio_backend_stop(&audio_backend);
            return 1;
        }

        /* 441 frames at 44.1 kHz correspond to a 10 ms production interval. */
        thd_sleep(10);

        /* Games need responsive input: poll Maple every 10 ms while the PS1
         * BIOS is running. Keep the slower cadence for the diagnostic cursor.
         */
        if (ps1_program_loaded || ++input_poll_ticks >= 8u) {
            input_poll_ticks = 0u;
            if (ps1_program_loaded) {
                if (!update_ps1_controller_input(&controller)) {
                    printf("ERROR: PS1 controller input update failed\n");
                    psx_kos_audio_backend_stop(&audio_backend);
                    return 1;
                }
            } else if (!update_demo_controller(&controller, &demo_cursor_x,
                                               &demo_cursor_y)) {
                printf("ERROR: controller-driven GPU display update failed\n");
                psx_kos_audio_backend_stop(&audio_backend);
                return 1;
            }
        }

        /* Keep diagnostics coarse: frequent framebuffer output can disturb pacing. */
        if (++ticks_since_report >= 500u) {
            printf("AUDIO: callbacks=%llu silence=%llu underrun=%llu "
                   "dropped=%llu queued=%lu\n",
                   (unsigned long long)audio_stream.callback_count,
                   (unsigned long long)audio_stream.silence_frames,
                   (unsigned long long)psx_machine.audio_output.underrun_frames,
                   (unsigned long long)psx_machine.audio_output.dropped_frames,
                   (unsigned long)psx_machine.audio_output.frame_count);
            if (ps1_program_loaded) {
                printf("PS1: PC=%08lx NEXT=%08lx STATUS=%08lx CAUSE=%08lx "
                       "IRQ=%04x DMA=%02lx\n",
                       (unsigned long)psx_machine.cpu.pc,
                       (unsigned long)psx_machine.cpu.next_pc,
                       (unsigned long)psx_machine.cop0_status,
                       (unsigned long)psx_machine.cop0_cause,
                       (unsigned)psx_irq_read_stat(&psx_machine.irq),
                       (unsigned long)psx_dma_active_mask(&psx_machine.dma));
            }
            ticks_since_report = 0u;
        }
    }
}
