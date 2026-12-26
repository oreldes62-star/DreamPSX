/* Menu de DreamPSX : liste des jeux, reglages, menu en cours de jeu. Tout est dessine par le PowerVR avec une seule texture (menu_font.h). */
#include <kos.h>
#include <dc/pvr.h>
#include <stdio.h>
#include <string.h>
#include "menu.h"
#include "menu_font.h"
#include "hw_pvr.h"
#include "covers.h"

#define ARRAY_N(a) ((int)(sizeof(a) / sizeof(a)[0]))
#define FONT_BIG 0
#define FONT_SMALL 1
#define FONT_TITLE 2

#define C_TEXT   0xfff2f4fau
#define C_DIM    0xff9aa3bdu
#define C_ACCENT 0xfff0661au
#define C_CARD   0xff171d33u
#define C_LINE   0xff2a3252u

static pvr_ptr_t g_tex;
static float g_fade = 1.0f;

/* ------------------------------------------------------------------ dessin */
bool menu_init(void)
{
    static uint16_t line[MENU_TEX_W] __attribute__((aligned(32)));
    g_tex = pvr_mem_malloc(MENU_TEX_W * MENU_TEX_H * 2u);
    if (!g_tex) return false;
    for (unsigned y = 0; y < MENU_TEX_H; ++y) {
        for (unsigned x = 0; x < MENU_TEX_W; ++x) {
            const uint8_t b = menu_pixels[(y * MENU_TEX_W + x) / 2u];
            line[x] = (uint16_t)(0x0fffu | (unsigned)((x & 1u) ? b & 15u : b >> 4) << 12);
        }
        pvr_txr_load(line, (uint8_t *)g_tex + y * MENU_TEX_W * 2u, sizeof line);
    }
    return true;
}

static void begin(void)
{
    static pvr_poly_hdr_t hdr;
    static bool ready;
    if (!ready) {
        pvr_poly_cxt_t cxt;
        pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, PVR_TXRFMT_ARGB4444 | PVR_TXRFMT_NONTWIDDLED, MENU_TEX_W, MENU_TEX_H, g_tex, PVR_FILTER_BILINEAR);
        cxt.gen.culling = PVR_CULLING_NONE;
        cxt.depth.comparison = PVR_DEPTHCMP_GEQUAL;
        pvr_poly_compile(&hdr, &cxt);
        ready = true;
    }
    pvr_prim(&hdr, sizeof hdr);
}

static uint32_t with_alpha(uint32_t c, float a)
{
    return (c & 0xffffffu) | (uint32_t)((float)(c >> 24) * a) << 24;
}

/* top : couleur du haut, bottom : du bas */
static void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t top, uint32_t bottom)
{
    pvr_vertex_t v;
    memset(&v, 0, sizeof v);
    top = with_alpha(top, g_fade); bottom = with_alpha(bottom, g_fade);
    v.flags = PVR_CMD_VERTEX; v.z = 2.0f;
    v.argb = top;    v.x = x0; v.y = y0; v.u = u0 / MENU_TEX_W; v.v = v0 / MENU_TEX_H; pvr_prim(&v, sizeof v);
    v.x = x1; v.u = u1 / MENU_TEX_W; pvr_prim(&v, sizeof v);
    v.argb = bottom; v.x = x0; v.y = y1; v.u = u0 / MENU_TEX_W; v.v = v1 / MENU_TEX_H; pvr_prim(&v, sizeof v);
    v.flags = PVR_CMD_VERTEX_EOL;
    v.x = x1; v.u = u1 / MENU_TEX_W; pvr_prim(&v, sizeof v);
}

static void rect2(float x, float y, float w, float h, uint32_t top, uint32_t bottom)
{
    quad(x, y, x + w, y + h, MENU_SOLID_X, MENU_SOLID_Y, MENU_SOLID_X, MENU_SOLID_Y, top, bottom);
}
static void rect(float x, float y, float w, float h, uint32_t c) { rect2(x, y, w, h, c, c); }

static void panel(float x, float y, float w, float h, float r, uint32_t c)
{
    const float a = MENU_CORNER_X, b = MENU_CORNER_Y, s = MENU_CORNER_SIZE, m = s / 2.0f;
    quad(x, y, x + r, y + r, a, b, a + m, b + m, c, c);
    quad(x + w - r, y, x + w, y + r, a + m, b, a + s, b + m, c, c);
    quad(x, y + h - r, x + r, y + h, a, b + m, a + m, b + s, c, c);
    quad(x + w - r, y + h - r, x + w, y + h, a + m, b + m, a + s, b + s, c, c);
    rect(x + r, y, w - 2 * r, r, c);
    rect(x, y + r, w, h - 2 * r, c);
    rect(x + r, y + h - r, w - 2 * r, r, c);
}

static unsigned next_char(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    unsigned c = *p++;
    /* UTF-8 pour les textes du menu ; les noms de fichiers du disque arrivent, eux, en Latin-1 (un octet = une lettre) */
    if (c >= 0xe0u && (p[0] & 0xc0u) == 0x80u && (p[1] & 0xc0u) == 0x80u) { c = (c & 15u) << 12 | (p[0] & 63u) << 6 | (p[1] & 63u); p += 2; }
    else if (c >= 0xc0u && c < 0xe0u && (p[0] & 0xc0u) == 0x80u) { c = (c & 31u) << 6 | (p[0] & 63u); p += 1; }
    *s = (const char *)p;
    return c;
}

static const MenuGlyph *find_glyph(int font, unsigned code)
{
    int lo = 0, hi = menu_fonts[font].count - 1;
    while (lo <= hi) {
        const int m = (lo + hi) / 2;
        const MenuGlyph *const g = &menu_fonts[font].glyph[m];
        if (g->code == code) return g;
        if (g->code < code) lo = m + 1; else hi = m - 1;
    }
    return code == '?' ? NULL : find_glyph(font, '?');
}

static float text_width(int font, const char *s)
{
    unsigned w = 0u;
    while (*s) {
        const unsigned c = next_char(&s);
        const MenuGlyph *const g = c == ' ' ? NULL : find_glyph(font, c);
        w += g ? g->advance : menu_fonts[font].space;
    }
    return (float)w / 16.0f;
}

/* y = haut de la ligne. max : largeur au-dela de laquelle le texte est coupe par « … » (0 = jamais). */
static float text(int font, float x, float y, float max, uint32_t c, const char *s)
{
    const float start = x;
    const bool cut = max > 0.0f && text_width(font, s) > max;
    const float limit = start + max - (cut ? text_width(font, "…") : 0.0f);
    while (*s) {
        const unsigned code = next_char(&s);
        const MenuGlyph *g = code == ' ' ? NULL : find_glyph(font, code);
        const float adv = (float)(g ? g->advance : menu_fonts[font].space) / 16.0f;
        if (cut && x + adv > limit) { g = find_glyph(font, 0x2026u); s = ""; }
        if (g) {
            const float gx = (float)(int)(x + 0.5f) + g->left, gy = y + g->top;
            quad(gx, gy, gx + g->w, gy + g->h, g->x, g->y, (float)g->x + g->w, (float)g->y + g->h, c, c);
        }
        x += adv;
    }
    return x - start;
}

/* Texte sur plusieurs lignes, coupe aux espaces. Renvoie le y suivant. */
static float paragraph(int font, float x, float y, float width, float step, int lines, uint32_t c, const char *s)
{
    char line[160];
    while (*s && lines-- > 0) {
        size_t n = 0u, fit = 0u;
        for (;;) {
            while (s[n] && s[n] != ' ') ++n;
            if (n >= sizeof line) break;
            memcpy(line, s, n); line[n] = 0;
            if (text_width(font, line) > width) break;
            fit = n;
            if (!s[n]) break;
            ++n;
        }
        if (fit == 0u || lines == 0) { snprintf(line, sizeof line, "%s", s); if (fit == 0u) fit = strlen(s); else if (!s[fit]) line[fit] = 0; }
        else { memcpy(line, s, fit); line[fit] = 0; }
        text(font, x, y, width, c, line);
        y += step;
        s += fit;
        while (*s == ' ') ++s;
    }
    return y;
}

static float hint(float x, float y, const char *button, uint32_t color, const char *label)
{
    const float r = MENU_BUTTON_SIZE;
    if (button[1]) {                       /* START : pastille allongee */
        const float w = text_width(FONT_SMALL, button) + 16.0f;
        panel(x, y, w, r, 10.0f, C_LINE);
        text(FONT_SMALL, x + 8.0f, y + 1.0f, 0, C_TEXT, button);
        x += w;
    } else {
        quad(x, y, x + r, y + r, MENU_BUTTON_X, MENU_BUTTON_Y, MENU_BUTTON_X + r, MENU_BUTTON_Y + r, color, color);
        text(FONT_SMALL, x + (r - text_width(FONT_SMALL, button)) / 2.0f, y + 1.0f, 0, 0xffffffffu, button);
        x += r;
    }
    return x + 8.0f + text(FONT_SMALL, x + 8.0f, y + 1.0f, 0, C_DIM, label) + 24.0f;
}
/* couleurs des boutons de la manette Dreamcast */
#define HINT_A 0xffd23b3bu
#define HINT_B 0xff2f6fd6u
#define HINT_X 0xffc9a21au
#define HINT_Y 0xff2f9e4fu

static void background(void)
{
    const float t = (float)(timer_ms_gettime64() % 24000u) / 24000.0f;
    rect2(0, 0, 640, 480, 0xff151c3cu, 0xff06080fu);
    for (int k = 0; k < 3; ++k) {                       /* larges bandes obliques qui glissent lentement */
        float x = (t + (float)k / 3.0f); x -= (float)(int)x;
        x = x * 1100.0f - 330.0f;
        pvr_vertex_t v;
        memset(&v, 0, sizeof v);
        v.z = 2.0f; v.u = (float)MENU_SOLID_X / MENU_TEX_W; v.v = (float)MENU_SOLID_Y / MENU_TEX_H;
        v.flags = PVR_CMD_VERTEX;
        v.argb = with_alpha(0x1a5a78d8u, g_fade);
        v.x = x + 190.0f; v.y = 0.0f;   pvr_prim(&v, sizeof v);
        v.x = x + 330.0f; v.y = 0.0f;   pvr_prim(&v, sizeof v);
        v.argb = 0x005a78d8u;
        v.x = x;          v.y = 480.0f; pvr_prim(&v, sizeof v);
        v.flags = PVR_CMD_VERTEX_EOL;
        v.x = x + 140.0f; v.y = 480.0f; pvr_prim(&v, sizeof v);
    }
}

static void header(const char *right)
{
    text(FONT_TITLE, 40, 26, 0, C_TEXT, "Dream");
    text(FONT_TITLE, 40 + text_width(FONT_TITLE, "Dream"), 26, 0, C_ACCENT, "PSX");
    if (right) text(FONT_SMALL, 600 - text_width(FONT_SMALL, right), 46, 0, C_DIM, right);
}

/* Un ecran complet du menu (hors jeu). */
static void frame(void (*draw)(void))
{
    pvr_wait_ready();
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_TR_POLY);
    begin();
    background();
    draw();
    pvr_list_finish();
    pvr_scene_finish();
}

/* ------------------------------------------------------------------ manette */
uint32_t menu_pad(void)
{
    maple_device_t *const dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    const cont_state_t *const st = dev ? (const cont_state_t *)maple_dev_status(dev) : NULL;
    uint32_t b;
    if (!st) return 0u;
    b = st->buttons;
    if (st->joyy < -64) b |= CONT_DPAD_UP;
    if (st->joyy > 64) b |= CONT_DPAD_DOWN;
    if (st->joyx < -64) b |= CONT_DPAD_LEFT;
    if (st->joyx > 64) b |= CONT_DPAD_RIGHT;
    return b;
}

static uint32_t g_prev = 0xffffffffu;         /* au debut d'un ecran : ignore ce qui est deja enfonce */
static uint64_t g_repeat;

/* Boutons qui viennent d'etre enfonces ; les directions se repetent si on les garde. */
static uint32_t pressed(void)
{
    const uint32_t dirs = CONT_DPAD_UP | CONT_DPAD_DOWN | CONT_DPAD_LEFT | CONT_DPAD_RIGHT;
    const uint32_t b = menu_pad(), fresh = b & ~g_prev;
    const uint64_t now = timer_ms_gettime64();
    uint32_t out = fresh;
    if (fresh & dirs) g_repeat = now + 350u;
    else if ((b & dirs) && now >= g_repeat) { out |= b & dirs; g_repeat = now + 90u; }
    g_prev = b;
    return out;
}
static void forget_buttons(void) { g_prev = 0xffffffffu; }

static int step_selection(int sel, int count, uint32_t p, int page)
{
    if (count <= 0) return 0;
    if (p & CONT_DPAD_UP) sel = sel > 0 ? sel - 1 : count - 1;
    if (p & CONT_DPAD_DOWN) sel = sel + 1 < count ? sel + 1 : 0;
    if (page && (p & CONT_DPAD_LEFT)) sel = sel - page < 0 ? 0 : sel - page;
    if (page && (p & CONT_DPAD_RIGHT)) sel = sel + page >= count ? count - 1 : sel + page;
    return sel;
}

static float approach(float v, float target) { const float d = target - v; return d > -0.5f && d < 0.5f ? target : v + d * 0.35f; }

/* ------------------------------------------------------------------ messages */
static const char *g_msg_title, *g_msg_text;
static void draw_message(void)
{
    header(NULL);
    panel(90, 140, 460, 200, 10, C_CARD);
    text(FONT_BIG, 116, 162, 408, C_TEXT, g_msg_title);
    paragraph(FONT_SMALL, 116, 202, 408, 24, 4, C_DIM, g_msg_text);
    hint(116, 304, "A", HINT_A, "Continuer");
}
void menu_message(const char *title, const char *msg)
{
    g_msg_title = title; g_msg_text = msg;
    forget_buttons();
    do frame(draw_message); while (!(pressed() & (CONT_A | CONT_B | CONT_START)));
    forget_buttons();
}

static void draw_loading(void)
{
    header(NULL);
    const char *const w = "Ouverture du jeu…";
    text(FONT_SMALL, 320 - text_width(FONT_SMALL, w) / 2.0f, 204, 0, C_DIM, w);
    float n = text_width(FONT_BIG, g_msg_title);
    if (n > 520.0f) n = 520.0f;
    text(FONT_BIG, 320 - n / 2.0f, 232, 520, C_TEXT, g_msg_title);
}
void menu_loading(const char *title) { g_msg_title = title; frame(draw_loading); }

/* ------------------------------------------------------------------ reglages */
static const char *const v_speed[] = { "Non", "Vitesse", "Détails" };
static const char *const v_sound[] = { "Coupé", "Automatique" };
static const char *const v_trig[] = { "L1 / R1", "L2 / R2" };
static const char *const v_yes[] = { "Non", "Oui" };
static const struct { const char *name, *help; uint8_t *value; const char *const *label; uint8_t count; } g_options[] = {
    { "Compteur de vitesse", "Affiche la vitesse du jeu en haut de l'écran. « Détails » ajoute les mesures techniques.", &g_settings.speed, v_speed, 3 },
    { "Son", "Automatique : le son s'allume quand le jeu tourne assez vite pour ne pas être haché.", &g_settings.sound, v_sound, 2 },
    { "Gâchettes", "Boutons PlayStation donnés par les gâchettes L et R de la manette.", &g_settings.triggers, v_trig, 2 },
    { "Stick comme croix", "Le stick analogique sert aussi de croix directionnelle dans les jeux.", &g_settings.stick, v_yes, 2 },
};
static int g_opt_sel;
static float g_opt_y;
static bool g_no_vmu;

static void options_body(float x, float y, float w)
{
    panel(x, y + g_opt_y, w, 38, 10, C_ACCENT);
    for (int i = 0; i < ARRAY_N(g_options); ++i) {
        const char *const v = g_options[i].label[*g_options[i].value];
        const float ry = y + (float)i * 42.0f, vw = text_width(FONT_BIG, v);
        const uint32_t c = i == g_opt_sel ? 0xffffffffu : C_TEXT;
        text(FONT_BIG, x + 16, ry + 5, 0, c, g_options[i].name);
        text(FONT_BIG, x + w - 34 - vw, ry + 5, 0, i == g_opt_sel ? 0xffffffffu : C_DIM, v);
        if (i == g_opt_sel) { text(FONT_BIG, x + w - 54 - vw, ry + 5, 0, c, "<"); text(FONT_BIG, x + w - 26, ry + 5, 0, c, ">"); }
    }
    const float hy = y + (float)ARRAY_N(g_options) * 42.0f + 14.0f;
    rect(x + 16, hy, w - 32, 1, C_LINE);
    paragraph(FONT_SMALL, x + 16, hy + 12, w - 32, 23, 3, C_DIM, g_no_vmu ? "Pas de VMU avec de la place : les réglages seront oubliés à l'extinction." : g_options[g_opt_sel].help);
}

/* Renvoie vrai quand on quitte l'ecran. */
static bool options_input(void)
{
    const uint32_t p = pressed();
    g_opt_sel = step_selection(g_opt_sel, ARRAY_N(g_options), p, 0);
    g_opt_y = approach(g_opt_y, (float)g_opt_sel * 42.0f);
    if (p & (CONT_DPAD_LEFT | CONT_DPAD_RIGHT | CONT_A)) {
        const uint8_t n = g_options[g_opt_sel].count;
        uint8_t *const v = g_options[g_opt_sel].value;
        *v = (uint8_t)((*v + ((p & CONT_DPAD_LEFT) ? n - 1u : 1u)) % n);
    }
    if (p & (CONT_DPAD_UP | CONT_DPAD_DOWN)) g_no_vmu = false;
    return (p & (CONT_B | CONT_START)) != 0u;
}

static void draw_options(void)
{
    header("Réglages");
    options_body(60, 100, 520);
    float x = hint(40, 430, "A", HINT_A, "Changer");
    hint(x, 430, "B", HINT_B, "Retour");
}

static void options_screen(void)
{
    const Settings before = g_settings;
    forget_buttons();
    g_no_vmu = false;
    do frame(draw_options); while (!options_input());
    if (memcmp(&before, &g_settings, sizeof before) != 0 && !settings_save()) {
        g_no_vmu = true;
        forget_buttons();
        do frame(draw_options); while (!options_input());
    }
    g_no_vmu = false;
    forget_buttons();
}

/* ------------------------------------------------------------------ liste des jeux */
#define ROWS 8
#define ROW_H 40.0f
static int g_sel, g_top;
static float g_bar;

static const char *format_name(PsxGameFormat f)
{
    return f == PSX_GAME_CHD ? "CHD" : f == PSX_GAME_ISO ? "ISO" : f == PSX_GAME_CUE ? "BIN / CUE" : "BIN";
}

static void draw_games(void)
{
    char s[64];
    if (g_game_count == 0u) {
        header(NULL);
        panel(60, 110, 520, 280, 10, C_CARD);
        text(FONT_BIG, 88, 132, 0, C_TEXT, "Aucun jeu trouvé");
        paragraph(FONT_SMALL, 88, 172, 464, 24, 8, C_DIM,
                  "Placez vos jeux sur le disque ou sur une carte SD, à la racine ou dans des dossiers. Formats reconnus : CHD, BIN avec ou sans CUE, ISO.");
        paragraph(FONT_SMALL, 88, 272, 464, 24, 3, C_DIM, "Pour changer de disque, insérez-le puis appuyez sur Y.");
        float x = hint(40, 430, "Y", HINT_Y, "Chercher à nouveau");
        hint(x, 430, "X", HINT_X, "Réglages");
        return;
    }
    snprintf(s, sizeof s, g_game_count > 1u ? "%u jeux" : "%u jeu", g_game_count);
    header(s);
    panel(40, 92 + g_bar, 360, ROW_H - 2.0f, 10, C_ACCENT);
    for (int r = 0; r < ROWS && g_top + r < (int)g_game_count; ++r) {
        const int i = g_top + r;
        text(FONT_BIG, 56, 92 + (float)r * ROW_H + 5, 328, i == g_sel ? 0xffffffffu : C_TEXT, g_games[i].title);
    }
    if ((int)g_game_count > ROWS) {                          /* position dans la liste */
        const float h = (float)ROWS * ROW_H - 2.0f, k = h * ROWS / (float)g_game_count, pos = (h - k) * (float)g_top / (float)((int)g_game_count - ROWS);
        rect(408, 92, 3, h, C_LINE);
        rect(408, 92 + pos, 3, k, C_DIM);
    }
    const GameEntry *const e = &g_games[g_sel];
    panel(424, 92, 176, 318, 10, C_CARD);
    rect(432, 100, COVER_SIZE, COVER_SIZE, 0xff0d1122u);
    if (covers_draw(432, 100)) begin();
    paragraph(FONT_BIG, 436, 268, 152, 27, 3, C_TEXT, e->title);
    rect(436, 354, 152, 1, C_LINE);
    if (e->size >= 10u * 1024u * 1024u) snprintf(s, sizeof s, "%s, %u Mo", format_name(e->format), (unsigned)(e->size / 1048576u));
    else snprintf(s, sizeof s, "%s, %u Ko", format_name(e->format), (unsigned)((e->size + 1023u) / 1024u));
    text(FONT_SMALL, 436, 361, 152, C_DIM, s);
    text(FONT_SMALL, 436, 382, 152, C_DIM, strncmp(e->path, "/sd", 3) == 0 ? "Carte SD" : "Disque");
    float x = hint(40, 430, "A", HINT_A, "Jouer");
    x = hint(x, 430, "X", HINT_X, "Réglages");
    hint(x, 430, "Y", HINT_Y, "Actualiser");
}

static const char *g_wait;
static void draw_wait(void)
{
    header(NULL);
    text(FONT_BIG, 320 - text_width(FONT_BIG, g_wait) / 2.0f, 220, 0, C_TEXT, g_wait);
}

static char g_keep[PSX_GAME_PATH_MAX];               /* jeu sur lequel revenir : le dernier choisi */
static void rescan(void)
{
    if (!g_keep[0]) snprintf(g_keep, sizeof g_keep, "%s", g_settings.last);
    g_wait = "Recherche des jeux…";
    frame(draw_wait); frame(draw_wait);                      /* deux fois : la premiere image n'est montree qu'a la suivante */
    storage_scan();
    g_sel = 0;
    for (unsigned i = 0; i < g_game_count; ++i) if (strcmp(g_games[i].path, g_keep) == 0) g_sel = (int)i;
    g_top = g_sel >= ROWS ? g_sel - ROWS + 1 : 0;
    g_bar = (float)(g_sel - g_top) * ROW_H;
}

const GameEntry *menu_choose_game(void)
{
    int shown = -1, waiting = -1;
    uint64_t since = 0u;
    g_fade = 1.0f;
    (void)covers_open();
    rescan();
    forget_buttons();
    for (;;) {
        frame(draw_games);
        if (g_game_count && g_sel != shown) {               /* l'image est lue quand la selection se pose, pour ne pas freiner le defilement */
            if (g_sel != waiting) { waiting = g_sel; since = timer_ms_gettime64(); covers_forget(); }
            else if (shown < 0 || timer_ms_gettime64() - since >= 160u) { covers_select(&g_games[g_sel]); shown = g_sel; }
        } else waiting = shown;
        const uint32_t p = pressed();
        if (p & CONT_X) { options_screen(); continue; }
        if (p & CONT_Y) { if (g_game_count) snprintf(g_keep, sizeof g_keep, "%s", g_games[g_sel].path); rescan(); forget_buttons(); covers_forget(); shown = waiting = -1; continue; }
        if (g_game_count == 0u) continue;
        g_sel = step_selection(g_sel, (int)g_game_count, p, ROWS);
        if (g_sel < g_top) g_top = g_sel;
        if (g_sel >= g_top + ROWS) g_top = g_sel - ROWS + 1;
        g_bar = approach(g_bar, (float)(g_sel - g_top) * ROW_H);
        if (p & (CONT_A | CONT_START)) { snprintf(g_keep, sizeof g_keep, "%s", g_games[g_sel].path); covers_close(); return &g_games[g_sel]; }
    }
}

/* ------------------------------------------------------------------ petit message pendant le jeu */
static char g_notice[96];
static bool g_notice_warn;
static uint64_t g_notice_end;
static void draw_notice(void)
{
    const float w = text_width(FONT_SMALL, g_notice) + 46.0f;
    begin();
    panel(320 - w / 2.0f, 424, w, 34, 10, 0xe0171d33u);
    rect(320 - w / 2.0f + 16, 437, 8, 8, g_notice_warn ? 0xffe05040u : C_ACCENT);
    text(FONT_SMALL, 320 - w / 2.0f + 32, 430, 0, C_TEXT, g_notice);
}
void menu_notice(const char *s, bool warn, unsigned ms)
{
    if (!s) { g_notice_end = 0u; hwpvr_set_overlay(NULL); return; }
    snprintf(g_notice, sizeof g_notice, "%s", s);
    g_notice_warn = warn; g_notice_end = timer_ms_gettime64() + ms;
    hwpvr_set_overlay(draw_notice);
}
void menu_notice_poll(void) { if (g_notice_end && timer_ms_gettime64() >= g_notice_end) menu_notice(NULL, false, 0u); }

/* ------------------------------------------------------------------ menu en cours de jeu */
static const char *const g_pause_items[] = { "Reprendre", "Réglages", "Recommencer le jeu", "Retour à la liste" };
static int g_pause_sel, g_confirm;
static float g_pause_y;
static bool g_pause_options;
static const char *g_pause_title;

static void draw_pause(void)
{
    begin();
    rect(0, 0, 640, 480, 0xb0000000u);
    if (g_pause_options) {
        panel(48, 70, 544, 330, 10, C_CARD);
        text(FONT_BIG, 80, 86, 0, C_TEXT, "Réglages");
        options_body(64, 126, 512);
        float x = hint(60, 418, "A", HINT_A, "Changer");
        hint(x, 418, "B", HINT_B, "Retour");
        return;
    }
    panel(150, 100, 340, 270, 10, C_CARD);
    text(FONT_SMALL, 174, 116, 292, C_DIM, g_pause_title);
    rect(174, 146, 292, 1, C_LINE);
    panel(162, 160 + g_pause_y, 316, 40, 10, C_ACCENT);
    for (int i = 0; i < ARRAY_N(g_pause_items); ++i)
        text(FONT_BIG, 178, 166 + (float)i * 46.0f, 290, i == g_pause_sel ? 0xffffffffu : C_TEXT, g_confirm == i ? "Sûr ? A pour valider" : g_pause_items[i]);
    float x = hint(174, 386, "A", HINT_A, "Valider");
    hint(x, 386, "B", HINT_B, "Reprendre");
}

PauseChoice menu_pause(PsxMachine *m, const char *title)
{
    PauseChoice choice = PAUSE_RESUME;
    Settings before = g_settings;
    g_pause_title = title;
    g_pause_sel = 0; g_pause_y = 0.0f; g_confirm = -1; g_pause_options = false; g_no_vmu = false;
    forget_buttons();
    hwpvr_set_overlay(draw_pause);
    for (;;) {
        hwpvr_present(m, "", "", "", "");
        if (g_pause_options) {
            if (options_input()) {
                if (memcmp(&before, &g_settings, sizeof before) != 0) { settings_save(); before = g_settings; }
                g_pause_options = false; forget_buttons();
            }
            continue;
        }
        const uint32_t p = pressed();
        const int sel = step_selection(g_pause_sel, ARRAY_N(g_pause_items), p, 0);
        if (sel != g_pause_sel) { g_pause_sel = sel; g_confirm = -1; }
        g_pause_y = approach(g_pause_y, (float)g_pause_sel * 46.0f);
        if (p & (CONT_B | CONT_START)) break;
        if (p & CONT_A) {
            if (g_pause_sel == 0) break;
            if (g_pause_sel == 1) { g_pause_options = true; g_opt_sel = 0; g_opt_y = 0.0f; forget_buttons(); continue; }
            if (g_confirm != g_pause_sel) { g_confirm = g_pause_sel; continue; }        /* la partie en cours serait perdue : deux appuis */
            choice = g_pause_sel == 2 ? PAUSE_RESTART : PAUSE_QUIT;
            break;
        }
    }
    hwpvr_set_overlay(NULL);
    while (menu_pad() & (CONT_A | CONT_B | CONT_START)) thd_sleep(10);            /* le jeu ne doit pas recevoir l'appui qui ferme le menu */
    return choice;
}
