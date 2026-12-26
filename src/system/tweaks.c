#include "dreampsx/tweaks.h"
#include "dreampsx/boot_config.h"
#include <ctype.h>
#include <string.h>

#define PATTERN_MAX 14u
typedef struct {
    const char *ids[6];
    unsigned count;                                   /* mots de la forme */
    struct { uint32_t value, mask; } word[PATTERN_MAX];
    unsigned index;                                   /* mot remplace */
    uint32_t replacement;
} Tweak;

#define EXACT 0xffffffffu
#define HIGH  0xffff0000u
#define OP    0xfc000000u
static const Tweak table[] = {
    /* Tekken 3, attente du VBlank : le jeu profite du temps libre pour raccourcir la chaine de dessin de l'image suivante (environ 30 000 instructions
     * par image), et s'arrete quand le temps manque. DreamPSX saute les maillons vides a peu de frais : l'appel est retire, le reste est garde
     * (l'adresse de la chaine, rangee juste apres, sert au VBlank). */
    { { "SLUS-00402", "SLPS-01300", "SLPS-91202", "SCES-01237", NULL }, 14u,
      { { 0xac400000u, HIGH }, { 0x0c000000u, OP }, { 0x24040001u, EXACT }, { 0x3c020000u, HIGH }, { 0x8c420000u, HIGH }, { 0u, EXACT },
        { 0x10400008u, EXACT }, { 0x3c020000u, HIGH }, { 0x0c000000u, OP }, { 0u, EXACT }, { 0x3c020000u, HIGH }, { 0x8c430000u, HIGH },
        { 0x3c020000u, HIGH }, { 0xac430000u, HIGH } }, 8u, 0u },
};
#define TWEAKS (sizeof table / sizeof table[0])
_Static_assert(TWEAKS <= 4u, "PsxTweaks.at");

const char *psx_tweaks_id_from_path(const char *path, char id[12])
{
    /* « cdrom:\SLUS_004.02;1 » -> « SLUS-00402 » */
    const char *name = path;
    unsigned n = 0u;
    id[0] = 0;
    for (const char *p = path; *p; ++p) if (*p == '\\' || *p == '/' || *p == ':') name = p + 1;
    for (const char *p = name; *p && *p != ';' && n < 10u; ++p) {
        if (n == 4u && (*p == '_' || *p == '-')) { id[n++] = '-'; continue; }
        if (n > 5u && *p == '.') continue;
        if (n < 4u ? !isalpha((unsigned char)*p) : !isdigit((unsigned char)*p)) { id[0] = 0; return id; }
        id[n++] = (char)toupper((unsigned char)*p);
    }
    id[n == 10u ? 10u : 0u] = 0;
    return id;
}

void psx_tweaks_init(PsxTweaks *t, const PsxDiscImage *disc)
{
    PsxIso9660 iso;
    PsxBootConfig config;
    PsxIso9660File exe;
    memset(t, 0, sizeof *t);
    memset(&config, 0, sizeof config);
    if (psx_iso9660_mount_disc(&iso, disc) && psx_boot_config_resolve(&iso, &config, &exe)) (void)psx_tweaks_id_from_path(config.boot_path, t->id);
}

static bool matches(const Tweak *w, const uint8_t *p, bool patched)
{
    for (unsigned i = 0u; i < w->count; ++i) {
        uint32_t v;
        memcpy(&v, p + 4u * i, 4u);
        if (i == w->index && patched) { if (v != w->replacement) return false; }
        else if ((v & w->word[i].mask) != w->word[i].value) return false;
    }
    return true;
}

void psx_tweaks_run(PsxTweaks *t, PsxMachine *m)
{
    bool searching = false;
    if (t->id[0] == 0 || m->elapsed_system_cycles < t->next) return;
    for (unsigned k = 0u; k < TWEAKS; ++k) {
        const Tweak *const w = &table[k];
        bool mine = false;
        for (unsigned i = 0u; i < 6u && w->ids[i]; ++i) mine |= strcmp(w->ids[i], t->id) == 0;
        if (!mine) continue;
        if (t->at[k] && matches(w, m->memory.ram + t->at[k], true)) continue;                    /* toujours en place */
        if (!t->at[k] || !matches(w, m->memory.ram + t->at[k], false)) {
            /* recherche par tranches de 64 Kio : pas de saccade */
            const uint32_t end = t->scan + 0x10000u < PSX_RAM_SIZE - 64u ? t->scan + 0x10000u : PSX_RAM_SIZE - 64u;
            t->at[k] = 0u;
            for (uint32_t a = t->scan < 0x10000u ? 0x10000u : t->scan; a < end; a += 4u)
                if (matches(w, m->memory.ram + a, false)) { t->at[k] = a; break; }
            searching = t->at[k] == 0u;
            if (searching) continue;
        }
        if (psx_memory_write32(&m->memory, 0x80000000u + t->at[k] + 4u * w->index, w->replacement)) t->active |= 1u << k;
    }
    t->scan = t->scan + 0x10000u < PSX_RAM_SIZE - 64u ? t->scan + 0x10000u : 0u;
    t->next = m->elapsed_system_cycles + (searching ? 1693440u : 33868800u);        /* 50 ms, puis une seconde */
}
