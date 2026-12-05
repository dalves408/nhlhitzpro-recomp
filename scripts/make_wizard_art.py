"""The pictures of both Windows Setups and the Linux installer, in the look of the game's menus (the colours of
native/ui/nhl_ui.c). All of it is drawn here: no game textures, manual scans or logos.

    python scripts/make_wizard_art.py          (Windows: the lettering is Bahnschrift)

Writes into native/installer/: wizard_back[_light].png, wizard_image[_light].png, wizard_small_<n>.png (the .iss
files; the plain names are the dark pictures) and linux-demo/side[_light].png (the Linux installer). The results are committed; run this again only to
change them. Needs Pillow."""
import math
import os
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / 'native' / 'installer'
ICON = ROOT / 'native' / 'resources' / 'nhl_hitz_pro.png'
SMALL_SIZES = (55, 64, 80, 96, 128)

NAVY0, NAVY1 = (22, 38, 72), (9, 15, 31)
ICE, ICE2 = (86, 142, 184), (48, 88, 138)
EDGE = (96, 190, 240)
CHROME = [(0, (252, 253, 254)), (.45, (176, 184, 192)), (.55, (118, 127, 137)), (1, (214, 219, 224))]
CRIMSON0, CRIMSON1 = (150, 22, 52), (74, 10, 32)
GOLD, WHITE, TEXT = (246, 226, 106), (246, 249, 252), (204, 220, 234)


def font(px, style):
    f = ImageFont.truetype(str(Path(os.environ.get('WINDIR', 'C:/Windows')) / 'Fonts' / 'bahnschrift.ttf'),
                           max(1, int(px)))
    f.set_variation_by_name(style)
    return f


def stop(g, t):
    for (a, ca), (b, cb) in zip(g, g[1:]):
        if t <= b:
            u = (t - a) / max(1e-6, b - a)
            return tuple(int(ca[i] + (cb[i] - ca[i]) * u) for i in range(3))
    return g[-1][1]


class Canvas:
    """Draws in layout units, scale pixels each."""

    def __init__(self, w, h, scale):
        self.s = scale
        self.im = Image.new('RGBA', (round(w * scale), round(h * scale)), (0, 0, 0, 0))

    def pts(self, p):
        return [(x * self.s, y * self.s) for x, y in p]

    def poly(self, p, grad=None, fill=None, edge=None, alpha=255):
        p = self.pts(p)
        if grad or fill:
            mask = Image.new('L', self.im.size, 0)
            ImageDraw.Draw(mask).polygon(p, fill=alpha)
            if grad:
                y0, y1 = min(q[1] for q in p), max(q[1] for q in p)
                column = Image.new('RGB', (1, self.im.height))
                for y in range(self.im.height):
                    column.putpixel((0, y), stop(grad, min(1, max(0, (y - y0) / max(1, y1 - y0)))))
                layer = column.resize(self.im.size).convert('RGBA')
            else:
                layer = Image.new('RGBA', self.im.size, fill + (255,))
            layer.putalpha(mask)
            self.im.alpha_composite(layer)
        if edge:
            ImageDraw.Draw(self.im).line(p + [p[0]], fill=edge + (255,), width=max(1, round(self.s)), joint='curve')

    def line(self, p, colour, width, alpha):
        layer = Image.new('RGBA', self.im.size, (0, 0, 0, 0))
        ImageDraw.Draw(layer).line(self.pts(p), fill=colour + (alpha,), width=max(1, round(width * self.s)))
        self.im.alpha_composite(layer)

    def ring(self, cx, cy, r, width, alpha, colour=(150, 215, 255)):
        layer = Image.new('RGBA', self.im.size, (0, 0, 0, 0))
        s = self.s
        ImageDraw.Draw(layer).ellipse([(cx - r) * s, (cy - r) * s, (cx + r) * s, (cy + r) * s],
                                      outline=colour + (alpha,), width=max(1, round(width * s)))
        self.im.alpha_composite(layer)

    def text(self, x, y, s, size, colour=WHITE, style='Bold', wide=1.0, track=0, shear=0.0):
        """Centred on (x, y); wide > 1 is the menus' extended look."""
        f = font(size * self.s, style)
        n = f.getlength(s) + track * self.s * max(0, len(s) - 1)
        pad = int(size * self.s)
        layer = Image.new('RGBA', (int(n) + 2 * pad, int(size * self.s * 1.8)), (0, 0, 0, 0))
        d = ImageDraw.Draw(layer)
        shadow = 2 * size / 24 * self.s
        layers = ((shadow, (0, 6, 18, 210)), (0, colour + (255,))) if sum(colour) > 330 else ((0, colour + (255,)),)
        for off, c in layers:                  # no shadow under dark text
            cx = pad + off
            for ch in (s if track else [s]):
                d.text((cx, layer.height / 2 + off), ch, font=f, fill=c, anchor='lm')
                cx += f.getlength(ch) + track * self.s
        if shear:
            layer = layer.transform(layer.size, Image.AFFINE, (1, shear, -shear * layer.height / 2, 0, 1, 0),
                                    Image.BICUBIC)
        layer = layer.resize((max(1, int(layer.width * wide)), layer.height), Image.LANCZOS)
        self.im.alpha_composite(layer, (int(x * self.s - (pad + n / 2) * wide), int(y * self.s - layer.height / 2)))


# the light pictures (Windows Setup when Windows is not in dark mode, Linux Setup when the desktop is not)
L_ICE, L_ICE2, L_BODY0, L_BODY1 = (180, 210, 234), (141, 180, 216), (232, 240, 248), (250, 252, 254)
L_RING, L_FG, L_TEXT = (60, 120, 180), (16, 38, 74), (46, 74, 110)


def side(light=False):
    """The Welcome and Finished pages' side picture (164:314)."""
    w, h = 246, 471
    c = Canvas(w, h, 410 * 2 / w)
    ice, ice2, body0, body1 = (L_ICE, L_ICE2, L_BODY0, L_BODY1) if light else (ICE, ICE2, NAVY0, NAVY1)
    c.poly([(0, 0), (w, 0), (w, h), (0, h)],
           grad=[(0, ice), (.13, ice2), (.135, body0), (.55, body1), (.88, body0), (.885, ice2), (1, ice)])
    for r, wd, a in ((292, 26, 22), (226, 4, 55), (170, 14, 18)):
        c.ring(172, 236, r, wd, a * 2 // 3 if light else a, L_RING if light else (150, 215, 255))
    for y in (.150, .165, .850, .868):
        c.line([(0, h * y), (w, h * y)], L_RING if light else (150, 210, 255), 1.5, 40 if light else 55)
    c.poly([(8, 20), (238, 20), (238, 150), (8, 150)], grad=[(0, (30, 90, 170)), (1, (8, 24, 66))])
    c.poly([(0, 12), (190, 12), (204, 4), (246, 4), (246, 22), (220, 22), (212, 16), (24, 16), (40, 34), (26, 34)],
           grad=CHROME)
    # our own lettering, not the game's logo
    c.text(120, 44, 'NHL', 21, wide=1.3, track=2, shear=.22)
    c.text(120, 87, 'HITZ', 62, wide=1.12, shear=.22)
    c.text(146, 130, 'PRO', 27, (150, 214, 255), wide=1.3, track=2, shear=.22)
    c.poly([(0, 150), (60, 150), (70, 158), (246, 158), (246, 164), (66, 164), (56, 156), (0, 156)], grad=CHROME)
    icon = Image.open(ICON).convert('RGBA').resize((round(130 * c.s),) * 2, Image.LANCZOS)
    c.im.alpha_composite(icon, (round(58 * c.s), round(196 * c.s)))
    c.poly([(16, 352), (230, 352), (216, 384), (2, 384)], grad=[(0, CRIMSON0), (1, CRIMSON1)])
    c.text(117, 368, 'PC RECOMPILATION', 14.5, GOLD, wide=1.08)
    for i, s in enumerate(('Original Xbox NHL Hitz Pro,', 'native on Windows and Linux')):
        c.text(123, 408 + i * 21, s, 13.5, L_TEXT if light else TEXT, 'SemiBold' if light else 'Regular')
    return c.im.resize((410, 785), Image.LANCZOS)


def back(light=False):
    """Behind every Setup page (497:360): the menus' navy and rings, with the title frame behind the heading.
    Light: pale ice, and a pale band under the heading (Setup writes it in black there)."""
    w, h = 745, 540
    c = Canvas(w, h, 1491 * 2 / w)
    c.poly([(0, 0), (w, 0), (w, h), (0, h)],
           grad=[(0, (246, 249, 252)), (1, (224, 234, 245))] if light else [(0, (18, 31, 60)), (1, (6, 10, 22))])
    for r, wd, a in ((340, 22, 12), (270, 3, 34), (420, 2, 24)):
        c.ring(610, 300, r, wd, a, L_RING if light else (130, 200, 255))
    c.poly([(0, 8), (640, 8), (614, 66), (0, 66)],
           grad=[(0, (222, 234, 247)), (1, (192, 214, 238))] if light else [(0, (30, 84, 160)), (1, (9, 24, 58))],
           alpha=235)
    c.poly([(0, 2), (600, 2), (614, -4), (700, -4), (700, 6), (656, 6), (628, 68), (540, 68), (550, 60),
            (622, 60), (646, 8), (0, 8)], grad=CHROME)
    c.line([(0, 486), (w, 486)], (74, 144, 208) if light else EDGE, 1.5, 70)
    return c.im.resize((1491, 1080), Image.LANCZOS).convert('RGB')


def main():
    side().convert('RGB').save(OUT / 'wizard_image.png')
    back().save(OUT / 'wizard_back.png')
    side(True).convert('RGB').save(OUT / 'wizard_image_light.png')
    back(True).save(OUT / 'wizard_back_light.png')
    icon = Image.open(ICON).convert('RGBA')
    for n in SMALL_SIZES:
        inner = round(n * .84)                  # clear of the page's edge and the title frame
        small = Image.new('RGBA', (n, n), (0, 0, 0, 0))
        small.alpha_composite(icon.resize((inner, inner), Image.LANCZOS), ((n - inner) // 2,) * 2)
        small.save(OUT / f'wizard_small_{n}.png')
    # the Linux installer's window is 880 x 600
    for light, name in ((False, 'side.png'), (True, 'side_light.png')):
        side(light).convert('RGB').resize((313, 600), Image.LANCZOS).crop((26, 0, 286, 600)).save(OUT / 'linux-demo' / name)
    print('wrote the wizard pictures to', OUT)


if __name__ == '__main__':
    main()
