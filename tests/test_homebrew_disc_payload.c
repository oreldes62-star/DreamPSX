#include "dreampsx/machine.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *bytes;
    size_t size;
} ImageReader;

static uint8_t ram[PSX_RAM_SIZE];
static uint8_t bios[PSX_BIOS_SIZE];
static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxMachine machine;

static bool read_at(void *context, size_t offset,
                    void *destination, size_t length)
{
    const ImageReader *image = (const ImageReader *)context;
    if (!image || offset > image->size || length > image->size - offset)
        return false;
    memcpy(destination, image->bytes + offset, length);
    return true;
}

static bool load_file(const char *path, uint8_t **bytes, size_t *size)
{
    FILE *file = fopen(path, "rb");
    long length;
    uint8_t *buffer;
    if (!file) return false;
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    buffer = malloc((size_t)length);
    if (!buffer) {
        fclose(file);
        return false;
    }
    if (fread(buffer, 1u, (size_t)length, file) != (size_t)length) {
        free(buffer);
        fclose(file);
        return false;
    }
    fclose(file);
    *bytes = buffer;
    *size = (size_t)length;
    return true;
}

int main(int argc, char **argv)
{
    char cue_path[512];
    char bin_path[512];
    uint8_t *cue = NULL;
    uint8_t *bin = NULL;
    size_t cue_size = 0u, bin_size = 0u;
    ImageReader image;
    PsxBootConfig config;
    uint16_t pixel = 0u;
    uint32_t first_instruction = 0u;

    assert(argc == 2);
    assert(snprintf(cue_path, sizeof(cue_path), "%s/GAME.CUE", argv[1]) <
           (int)sizeof(cue_path));
    assert(snprintf(bin_path, sizeof(bin_path), "%s/GAME.BIN", argv[1]) <
           (int)sizeof(bin_path));
    assert(load_file(cue_path, &cue, &cue_size));
    assert(load_file(bin_path, &bin, &bin_size));
    image.bytes = bin;
    image.size = bin_size;

    assert(psx_machine_init(&machine, ram, sizeof(ram), bios, sizeof(bios),
                            vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    assert(psx_machine_boot_from_cue_reader(&machine, (const char *)cue,
        cue_size, bin_size, read_at, &image, &config));
    assert(machine.cdrom.disc.mounted);
    assert(machine.cdrom.disc.mode == PSX_DISC_MODE1_2048);
    assert(machine.cdrom.disc.source == NULL);
    assert(machine.cpu.pc == 0x80010000u);
    assert(psx_memory_read32(&machine.memory, 0x10000u, &first_instruction));
    assert(first_instruction == 0x3c081f80u);

    /* Execute the generated PS-X EXE's GP0 fill command sequence. */
    for (unsigned step = 0u; step < 32u; ++step)
        assert(psx_machine_step(&machine));
    assert(psx_machine_advance_system_cycles(&machine, 100000u));
    assert(psx_gpu_vram_read(&machine.gpu, 40u, 40u, &pixel));
    if (pixel != 0x001fu)
        fprintf(stderr, "homebrew pixel at 40,40 = 0x%04x, PC=0x%08x, GPU status=0x%08x\\n",
                pixel, machine.cpu.pc, machine.gpu.status);
    assert(pixel == 0x001fu);

    free(cue);
    free(bin);
    puts("generated homebrew CUE/BIN boots and draws its red square");
    return 0;
}
