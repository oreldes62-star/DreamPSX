#!/usr/bin/env python3
"""Fabrique platform/dreamcast/game-frontend/menu_font.h : une texture 512x256 en 16 niveaux de transparence avec les lettres du menu (Inter, licence SIL OFL 1.1)."""
import sys
from PIL import Image, ImageDraw, ImageFont
D = '/usr/share/fonts/opentype/inter/'
CHARS = [chr(c) for c in range(33, 127)] + list('àâäçéèêëîïôöùûüœÀÂÇÉÈÊËÎÏÔÙÛÜŒ’«»…•·×°—')
FONTS = [('InterDisplay-SemiBold.otf', 22, CHARS), ('Inter-Medium.otf', 17, CHARS), ('InterDisplay-ExtraBold.otf', 38, sorted(set('DreamPSX')))]
W, H, PAD = 512, 256, 1
im = Image.new('L', (W, H), 0); dr = ImageDraw.Draw(im)
x = y = 0; row = 0; out = []
def place(w, h):
    global x, y, row
    if x + w + PAD > W: x = 0; y += row + PAD; row = 0
    if y + h > H: sys.exit('texture trop petite')
    p = (x, y); x += w + PAD; row = max(row, h); return p
# formes : pixel plein, disque lisse (coins arrondis), pastille des boutons
def disc(r):
    s = 8; b = Image.new('L', (2 * r * s, 2 * r * s), 0); ImageDraw.Draw(b).ellipse((0, 0, 2 * r * s - 1, 2 * r * s - 1), fill=255)
    return b.resize((2 * r, 2 * r), Image.LANCZOS)
shapes = {}
px, py = place(4, 4); dr.rectangle((px, py, px + 3, py + 3), fill=255); shapes['SOLID'] = (px + 2, py + 2, 0, 0)
for name, r in (('CORNER', 10), ('BUTTON', 12)):
    p = place(2 * r, 2 * r); im.paste(disc(r), p); shapes[name] = (p[0], p[1], 2 * r, 2 * r)
metrics = []
for fi, (file, size, chars) in enumerate(FONTS):
    f = ImageFont.truetype(D + file, size); asc, desc = f.getmetrics()
    metrics.append((asc, asc + desc, round(f.getlength(' ') * 16)))
    glyphs = []
    for c in sorted(chars):
        l, t, r, b = f.getbbox(c)
        w, h = r - l, b - t
        g = Image.new('L', (w, h), 0); ImageDraw.Draw(g).text((-l, -t), c, font=f, fill=255)
        p = place(w, h); im.paste(g, p)
        glyphs.append((ord(c), p[0], p[1], w, h, l, t, round(f.getlength(c) * 16)))
    out.append(glyphs)
print('utilise', y + row, 'lignes sur', H, file=sys.stderr)
im.save(sys.argv[2]) if len(sys.argv) > 2 else None
o = open(sys.argv[1], 'w')
o.write('/* Fichier genere par tools/make_menu_font.py. Lettres : police Inter, Copyright The Inter Project Authors, licence SIL Open Font License 1.1. */\n')
o.write('#include <stdint.h>\n#define MENU_TEX_W %d\n#define MENU_TEX_H %d\n' % (W, H))
o.write('typedef struct { uint16_t code; uint16_t x; uint8_t y, w, h; int8_t left, top; uint16_t advance; } MenuGlyph;   /* advance en 1/16 de pixel */\n')
for n, (a, b, c, d) in shapes.items(): o.write('enum { MENU_%s_X = %d, MENU_%s_Y = %d, MENU_%s_SIZE = %d };\n' % (n, a, n, b, n, c))
for i, g in enumerate(out): o.write('static const MenuGlyph menu_glyphs%d[] = {%s};\n' % (i, ','.join('{%d,%d,%d,%d,%d,%d,%d,%d}' % t for t in g)))
o.write('static const struct { const MenuGlyph *glyph; uint16_t count; uint8_t ascent, height; uint16_t space; } menu_fonts[] = {%s};\n' %
        ','.join('{menu_glyphs%d,%d,%d,%d,%d}' % (i, len(g), *metrics[i]) for i, g in enumerate(out)))
data = im.tobytes(); packed = bytes((data[i] + 8) // 17 << 4 | (data[i + 1] + 8) // 17 for i in range(0, len(data), 2))
o.write('/* deux pixels par octet, le premier dans les bits hauts */\nstatic const uint8_t menu_pixels[%d] = {\n' % len(packed))
for i in range(0, len(packed), 64): o.write(','.join(map(str, packed[i:i + 64])) + ',\n')
o.write('};\n')
