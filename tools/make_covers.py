#!/usr/bin/env python3
"""Illustrations du menu : des images originales, dessinees par ce programme (aucune jaquette, aucun personnage ni logo de jeu n'est repris).
Usage : make_covers.py platform/dreamcast/game-frontend/covers.h [dossier d'apercu]        (demande cairocffi, numpy, Pillow)"""
import io, math, random, sys
import cairocffi as C
import numpy as np
from PIL import Image

N = 320

def hexc(h, a=1.0):
    return (int(h[0:2], 16) / 255, int(h[2:4], 16) / 255, int(h[4:6], 16) / 255, a)

class Art:
    def __init__(self, top, bottom):
        self.s = C.ImageSurface(C.FORMAT_RGB24, N, N)
        self.c = C.Context(self.s)
        self.box(0, 0, N, N, self.grad(0, 0, 0, N, [(0, top), (1, bottom)]))
    def grad(self, x0, y0, x1, y1, stops):
        g = C.LinearGradient(x0, y0, x1, y1)
        for p, c in stops: g.add_color_stop_rgba(p, *(hexc(c) if isinstance(c, str) else hexc(*c)))
        return g
    def glow(self, x, y, r, col, a=1.0):
        g = C.RadialGradient(x, y, 0, x, y, r)
        for k in range(9):
            t = k / 8; g.add_color_stop_rgba(t, *hexc(col, a * (1 - t) ** 2))
        self.c.set_source(g); self.c.rectangle(x - r, y - r, 2 * r, 2 * r); self.c.fill()
    def src(self, p):
        if isinstance(p, C.Pattern): self.c.set_source(p)
        elif isinstance(p, tuple): self.c.set_source_rgba(*hexc(*p))
        else: self.c.set_source_rgba(*hexc(p))
    def box(self, x, y, w, h, p): self.src(p); self.c.rectangle(x, y, w, h); self.c.fill()
    def disc(self, x, y, r, p): self.src(p); self.c.arc(x, y, r, 0, 2 * math.pi); self.c.fill()
    def poly(self, pts, p, smooth=False):
        c = self.c; self.src(p); c.move_to(*pts[0])
        if smooth:
            for i in range(1, len(pts) - 1):
                mx, my = (pts[i][0] + pts[i + 1][0]) / 2, (pts[i][1] + pts[i + 1][1]) / 2
                x0, y0 = c.get_current_point(); qx, qy = pts[i]
                c.curve_to(x0 + 2 * (qx - x0) / 3, y0 + 2 * (qy - y0) / 3, mx + 2 * (qx - mx) / 3, my + 2 * (qy - my) / 3, mx, my)
            c.line_to(*pts[-1])
        else:
            for q in pts[1:]: c.line_to(*q)
        c.close_path(); c.fill()
    def line(self, pts, w, p, cap=True):
        c = self.c; self.src(p); c.set_line_width(w)
        c.set_line_cap(C.LINE_CAP_ROUND if cap else C.LINE_CAP_BUTT); c.set_line_join(C.LINE_JOIN_ROUND)
        c.move_to(*pts[0])
        for q in pts[1:]: c.line_to(*q)
        c.stroke()
    def image(self, grain=5, seed=1):
        a = np.frombuffer(self.s.get_data(), np.uint8).reshape(N, self.s.get_stride() // 4, 4)[:, :N, 2::-1].astype(np.int16)
        a = a + np.random.default_rng(seed).integers(-grain, grain + 1, (N, N, 1))
        return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))

def ridge(rnd, y, amp, step, rough=0.5):
    pts, x, h = [(-10, N + 10)], -10, y
    while x < N + step:
        pts.append((x, h)); x += step * rnd.uniform(.6, 1.4); h = y + rnd.uniform(-amp, amp)
    return pts + [(N + 10, N + 10)]

def leaf(a, x, y, length, ang, w, col, rib=None):
    c = a.c; c.save(); c.translate(x, y); c.rotate(ang)
    a.src(col); c.move_to(0, 0); c.curve_to(length * .3, -w, length * .75, -w * .8, length, 0); c.curve_to(length * .75, w * .8, length * .3, w, 0, 0); c.fill()
    if rib: a.line([(length * .05, 0), (length * .92, 0)], 1.3, rib)
    c.restore()

def frond(a, x, y, length, ang, bend, col, n=13):
    px, py, th = x, y, ang
    for i in range(n):
        t = i / n; s = length / n
        nx, ny = px + math.cos(th) * s, py + math.sin(th) * s
        l = length * .42 * math.sin(math.pi * (t * .85 + .12))
        leaf(a, nx, ny, l, th + 1.0, l * .13, col); leaf(a, nx, ny, l, th - 1.0, l * .13, col)
        a.line([(px, py), (nx, ny)], 3 * (1 - t) + 1, col)
        px, py, th = nx, ny, th + bend / n

def jungle():
    r = random.Random(4); a = Art('ffd58a', 'f58f5a')
    a.glow(170, 104, 170, 'fff6cf', .95); a.disc(170, 104, 40, 'fff3c4')
    for k, (y, col) in enumerate([(150, 'd9905f'), (168, 'a9835d'), (186, '5f8060')]):
        a.poly(ridge(r, y, 16 - 2 * k, 34), col, True)
    for x, h, col in [(58, 92, '6f8d63'), (98, 70, '6f8d63'), (262, 98, '55795b')]:        # arbres lointains
        a.line([(x, 200), (x + 3, 200 - h)], 5, col)
        for k in range(6): a.disc(x + 3 + r.uniform(-20, 20), 200 - h + r.uniform(-9, 9), r.uniform(11, 17), col)
    # gorge et cascade
    a.poly([(0, 206), (112, 202), (128, 330), (0, 330)], a.grad(0, 200, 0, 320, [(0, '3f6b46'), (1, '17342f')]))
    a.poly([(320, 200), (208, 202), (190, 330), (320, 330)], a.grad(0, 200, 0, 320, [(0, '38623f'), (1, '132e2b')]))
    a.poly([(112, 202), (208, 202), (190, 330), (128, 330)], a.grad(0, 200, 0, 320, [(0, 'e9f7ee'), (.5, '8fd0cf'), (1, '3b8f9d')]))
    for k in range(13):
        x = 119 + k * 6.6; a.line([(x, 206 + r.uniform(0, 20)), (159 + (x - 159) * .72, 316)], r.uniform(1, 2.6), ('ffffff', .5))
    a.glow(160, 316, 74, 'ffffff', .85)
    # pont de planches
    def sag(t, y): return (62 + 196 * t, y + 74 * t * (1 - t))
    for k in range(17):
        x, y = sag(k / 16, 214); a.poly([(x - 5, y - 2), (x + 5, y - 2), (x + 7, y + 11), (x - 7, y + 11)], '8a5a34' if k % 2 else 'a56d3e')
        x2, y2 = sag(k / 16, 186); a.line([(x2, y2), (x, y)], 1.4, '5b3a24')
    a.line([sag(k / 24, 186) for k in range(25)], 3, '5b3a24')
    for x in (58, 262): a.line([(x, 172), (x, 228)], 8, '5b3a24')
    # premier plan
    for x, y, l, an, b in [(-14, 330, 150, -1.35, .8), (-30, 262, 105, -.7, .9), (334, 330, 150, -1.79, -.8), (350, 258, 105, -2.44, -.9)]: frond(a, x, y, l, an, b, '12402f')
    for x, y, l, an, b in [(10, 340, 112, -1.3, 1.1), (310, 340, 112, -1.84, -1.1), (-8, -6, 150, .55, .7), (328, -6, 150, 2.6, -.7)]: frond(a, x, y, l, an, b, '0a2a22')
    for i in range(9):
        leaf(a, 160 + (i - 4) * 26, 336, 62 + 10 * abs(i - 4), -math.pi / 2 + (i - 4) * .13, 11, '0d3328', '1b5a41')
    for x, y in [(66, 292), (252, 298), (92, 306)]:
        for k in range(5): leaf(a, x, y, 13, k * 1.257, 4.5, 'ff7f6a')
        a.disc(x, y, 3.2, 'ffe08a')
    return a.image()

def fighter(a, x, y, s, d, col, cloth, belt):
    """Silhouette anonyme en garde ; d = 1 regarde a droite."""
    P = lambda px, py: (x + d * px * s, y + py * s)
    L = lambda pts, w, c: a.line([P(*q) for q in pts], w * s, c)
    L([(-3, -46), (-21, -25), (-27, 0)], 12, cloth); L([(3, -46), (18, -27), (17, 0)], 12, cloth)        # jambes
    L([(-28, -1), (-20, -1)], 6, col); L([(17, -1), (26, -1)], 6, col)
    a.poly([P(-11, -84), P(12, -84), P(10, -44), P(-9, -44)], cloth)
    L([(-8, -80), (2, -62), (17, -83)], 9, cloth); L([(9, -80), (20, -68), (33, -82)], 9, cloth)          # bras
    a.disc(*P(19, -87), 5.2 * s, col); a.disc(*P(34, -83), 5.4 * s, col)
    a.disc(*P(3, -98), 9.5 * s, col)
    L([(-10, -51), (10, -51)], 5, belt); L([(5, -50), (9, -37)], 3.2, belt); L([(4, -50), (2, -36)], 3.2, belt)

def dojo():
    r = random.Random(8); a = Art('2a0b22', 'd8432e')
    a.glow(160, 142, 210, 'ff9a4a', .8); a.disc(160, 142, 88, a.grad(0, 54, 0, 230, [(0, 'ffe2a0'), (1, 'ff7440')]))
    for y, x0, x1 in [(118, 40, 150), (150, 178, 300), (176, 20, 120)]:
        a.line([(x0, y), (x1, y)], 7, ('8e2433', .55))
    a.poly(ridge(r, 206, 16, 40), '8c2233', True); a.poly(ridge(r, 222, 9, 30), '5a1430', True)
    def roof(cx, y, w, h, col):
        a.poly([(cx - w, y), (cx - w * .8, y - h * .28), (cx - w * .3, y - h), (cx + w * .3, y - h), (cx + w * .8, y - h * .28), (cx + w, y), (cx + w * .7, y - 1), (cx - w * .7, y - 1)], col)
    for cx in (-4, 324):                                                                       # pavillons
        for k, w in enumerate((74, 60, 46)):
            y = 206 - 44 * k; a.box(cx - w * .6, y, w * 1.2, 34, '2b0a1f'); roof(cx, y + 2, w, 20, '1c0718')
            for j in range(-3, 4): a.box(cx + j * 13 - 3, y + 11, 6, 13, ('ffb45a', .9))
    a.poly([(20, 236), (300, 236), (344, 330), (-24, 330)], a.grad(0, 236, 0, 320, [(0, 'a5502f'), (1, '3b1220')]))
    for k in range(-9, 10): a.line([(160 + k * 15.5, 236), (160 + k * 34, 330)], 1.2, ('2b0a1a', .55))
    for y in (250, 270, 298): a.line([(-20, y), (340, y)], 1, ('2b0a1a', .4))
    a.box(8, 231, 304, 6, '2b0a1f')
    a.c.save(); a.c.translate(160, 288); a.c.scale(1, .13); a.glow(-58, 0, 60, '14040f', .9); a.glow(58, 0, 60, '14040f', .9); a.c.restore()
    fighter(a, 104, 286, 1.42, 1, '8a4a34', '2a1024', 'e8502f'); fighter(a, 218, 286, 1.42, -1, '6e3626', 'f3dfc6', '1a0716')
    for x, y in [(52, 74), (268, 74), (98, 44), (222, 44)]:                                        # lanternes
        a.glow(x, y, 40, 'ffb050', .75); a.c.save(); a.c.translate(x, y); a.c.scale(1, 1.15); a.disc(0, 0, 11.5, 'ff6a3a'); a.disc(0, 0, 6, 'ffc070'); a.c.restore()
        a.box(x - 5, y - 16, 10, 3.5, '2a0b1c'); a.box(x - 5, y + 12.5, 10, 3.5, '2a0b1c')
    a.c.set_line_width(1.6); a.src('2a0b1c'); a.c.move_to(-4, 40)
    a.c.curve_to(60, 70, 110, 10, 160, 20); a.c.curve_to(210, 10, 260, 70, 324, 40); a.c.stroke()
    for _ in range(26):
        x, y = r.uniform(0, 320), r.uniform(20, 300); leaf(a, x, y, r.uniform(5, 9), r.uniform(0, 6.3), 2.3, ('ffb9a0', .85))
    return a.image()

def cave():
    r = random.Random(12); a = Art('0b1526', '16263a')
    # ouverture sur les montagnes
    a.box(60, 20, 200, 230, a.grad(0, 20, 0, 230, [(0, '5fa3cf'), (1, 'e9f5fb')])); a.glow(214, 66, 90, 'ffffff', .9)
    a.poly([(50, 210), (84, 128), (104, 156), (140, 78), (170, 132), (186, 112), (226, 170), (262, 140), (280, 220), (280, 260), (50, 260)], '7d9dbb')
    a.poly([(140, 78), (170, 132), (158, 138), (148, 122), (140, 142), (130, 126), (118, 130)], 'ffffff')
    a.poly([(186, 112), (206, 141), (194, 146), (186, 138), (176, 144), (173, 129)], 'ffffff'); a.poly([(84, 128), (95, 143), (86, 152), (75, 150)], 'ffffff')
    a.poly([(40, 226), (100, 206), (160, 218), (220, 204), (290, 222), (290, 270), (40, 270)], 'dcebf5', True)
    # sol enneige
    a.poly([(-10, 262), (60, 236), (160, 244), (260, 234), (330, 260), (330, 330), (-10, 330)], a.grad(0, 236, 0, 320, [(0, 'eaf5fc'), (1, '6d8fb0')]), True)
    for k in range(9):
        t = k / 8; s = 1 - .62 * t; x = 150 + (9 if k % 2 else -9) * s + 18 * math.sin(t * 2.6)
        a.c.save(); a.c.translate(x, 312 - 72 * t); a.c.scale(1, .5); a.disc(0, 0, 6.5 * s, ('4d7196', .8)); a.c.restore()
    # arche de pierre
    def rock(x, y, w, h, base):
        c = [int(base[i:i + 2], 16) for i in (0, 2, 4)]; j = r.uniform(.86, 1.14); col = '%02x%02x%02x' % tuple(min(255, int(v * j)) for v in c)
        a.poly([(x + r.uniform(0, 4), y + r.uniform(0, 3)), (x + w - r.uniform(0, 4), y + r.uniform(0, 3)), (x + w - r.uniform(0, 3), y + h - r.uniform(0, 3)), (x + r.uniform(0, 3), y + h - r.uniform(0, 3))], col)
        a.line([(x + 4, y + 3), (x + w - 5, y + 3)], 1.6, ('c4d8e6', .35))
    for side in (56, 226):
        a.box(side, 84, 38, 164, '1a2838')
        for k in range(6): rock(side, 84 + 27 * k, 38, 26, '4a6076')
    a.poly([(46, 84), (64, 52), (160, 34), (256, 52), (274, 84)], '1a2838')
    for k in range(7): rock(48 + 32 * k, 60 - 9 * (1 - abs(k - 3) / 3), 31, 28, '546b82')
    for x in (75, 245):                                                                          # signes graves
        for k in range(4):
            y = 122 + 27 * k; a.c.set_line_width(2); a.src('1f3042')
            if k % 2: a.c.rectangle(x - 7, y - 6, 14, 12)
            else: a.c.arc(x, y, 7, 0, 6.3)
            a.c.stroke(); a.disc(x, y, 2, '1f3042')
    for x in range(56, 270, 11):
        h = r.uniform(7, 24); a.poly([(x, 80), (x + 9, 80), (x + 4.5, 80 + h)], ('dff2fc', .9))
    # roche sombre au premier plan
    a.poly([(-5, -5), (325, -5), (325, 30), (290, 44), (262, 30), (226, 40), (190, 22), (150, 32), (112, 18), (78, 38), (46, 30), (24, 50), (-5, 40)], '070e1a')
    a.poly([(-5, 0), (26, 40), (36, 96), (22, 150), (40, 206), (26, 262), (48, 325), (-5, 325)], '0a1322'); a.poly([(325, 0), (298, 40), (286, 100), (300, 152), (282, 214), (298, 266), (274, 325), (325, 325)], '0a1322')
    for x in (30, 292):                                                                          # torches
        a.glow(x, 118, 84, 'ff9a3c', .75); a.line([(x, 130), (x, 162)], 6, '3b2617'); a.box(x - 6, 126, 12, 6, '8a6236')
        a.poly([(x - 8, 127), (x - 10, 114), (x - 2, 92), (x + 3, 104), (x + 9, 98), (x + 9, 118), (x + 7, 127)], 'ff8a2a', True); a.poly([(x - 4, 127), (x - 5, 117), (x + 1, 105), (x + 5, 118), (x + 4, 127)], 'ffe48a', True)
    a.line([(196, -4), (194, 60), (198, 120), (195, 176)], 3.4, '9c7a4c'); a.disc(195, 180, 5, '8a693e')           # corde
    for _ in range(80): a.disc(r.uniform(60, 262), r.uniform(60, 312), r.uniform(.7, 2), ('ffffff', .8))
    return a.image()

def disc():
    """Image neutre pour tous les autres jeux : le menu la teinte selon le nom."""
    a = Art('dcdcdc', '5a5a5a')
    for k in range(9):
        x = -120 + 62 * k; a.poly([(x + 150, 0), (x + 178, 0), (x + 8, 320), (x - 20, 320)], ('ffffff', .07))
    a.c.save(); a.c.translate(166, 300); a.c.scale(1, .12); a.glow(0, 0, 150, '000000', .7); a.c.restore()
    a.disc(160, 156, 122, 'f4f4f4'); a.disc(160, 156, 119, a.grad(60, 50, 260, 262, [(0, 'ffffff'), (.5, 'a8a8a8'), (1, 'e6e6e6')]))
    for k in range(60):                                                                          # reflets en eventail
        t = k / 60 * 2 * math.pi; v = .5 + .5 * math.cos(2 * t - 1.6); v = v ** 5
        a.src(('ffffff', .75 * v)); a.c.move_to(160, 156); a.c.arc(160, 156, 118, t, t + .115); a.c.close_path(); a.c.fill()
    for rad in range(48, 117, 6):
        a.c.arc(160, 156, rad, 0, 6.3); a.c.set_line_width(.8); a.src(('505050', .3)); a.c.stroke()
    a.disc(160, 156, 43, 'd0d0d0'); a.disc(160, 156, 38, 'f2f2f2'); a.disc(160, 156, 18, '8a8a8a'); a.disc(160, 156, 16, '6d6d6d')
    return a.image(3)

arts = [('jungle', jungle()), ('dojo', dojo()), ('cave', cave()), ('disc', disc())]
out = ['/* Fichier genere par tools/make_covers.py : illustrations originales du menu, en JPEG. */', '#include <stdint.h>']
for name, im in arts:
    b = io.BytesIO(); im.resize((256, 256), Image.LANCZOS).save(b, 'JPEG', quality=84); d = b.getvalue()
    out.append('static const uint8_t cover_%s[%d] = {%s};' % (name, len(d), ','.join(map(str, d))))
    if len(sys.argv) > 2: im.save('%s/%s.png' % (sys.argv[2], name))
    print(name, len(d))
open(sys.argv[1], 'w').write('\n'.join(out) + '\n')
