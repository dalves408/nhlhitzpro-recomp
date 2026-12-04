"""Store and README art, in the look of the Setup cover (scripts/make_wizard_art.py) and the game's menus.
All of it is drawn here: no game textures, manual scans or logos.

    python scripts/make_store_art.py          (Windows: the lettering is Bahnschrift)

Writes into docs/images/store/:
    header.png          1280 x 400   the README banner
    social-preview.png  1280 x 640   GitHub's social preview (Settings > General > Social preview)
    capsule.png          600 x 900   a store cover, the Setup cover at store size
    icon-512.png         512 x 512   the game icon
The results are committed; run this again only to change them. Needs Pillow."""
from pathlib import Path

from PIL import Image

from make_wizard_art import (CHROME, CRIMSON0, CRIMSON1, EDGE, GOLD, ICON, TEXT, Canvas, side)

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / 'docs' / 'images' / 'store'


def banner(w, h, tagline=True):
    """A wide banner: navy with the menus' rings, the title frame on the left, the icon on the right."""
    c = Canvas(w, h, 2)
    c.poly([(0, 0), (w, 0), (w, h), (0, h)], grad=[(0, (20, 36, 70)), (.6, (10, 17, 35)), (1, (6, 10, 22))])
    cx, cy = w * .80, h * .52
    for r, wd, a in ((h * .78, 24, 14), (h * .62, 3, 40), (h * .95, 2, 26), (h * .44, 12, 18)):
        c.ring(cx, cy, r, wd, a, (130, 200, 255))
    for y in (h * .07, h * .085, h * .915, h * .93):
        c.line([(0, y), (w, y)], (150, 210, 255), 1.5, 45)
    # the title frame: blue plate, chrome edge, as on the Setup cover and the F1 menu's heading
    fx, fw = w * .04, w * .52
    top, bot = h * .16, h * .68
    c.poly([(fx, top), (fx + fw, top), (fx + fw - 28, bot), (fx - 28, bot)],
           grad=[(0, (30, 90, 170)), (1, (8, 24, 66))])
    c.poly([(0, top - 10), (fx + fw - 40, top - 10), (fx + fw - 30, top - 18), (fx + fw + 30, top - 18),
            (fx + fw + 30, top - 4), (fx + fw - 6, top - 4), (fx + fw - 14, top - 8), (0, top - 8)], grad=CHROME)
    c.poly([(0, bot + 2), (fx + 70, bot + 2), (fx + 82, bot + 12), (fx + fw - 30, bot + 12), (fx + fw - 30, bot + 18),
            (fx + 76, bot + 18), (fx + 64, bot + 8), (0, bot + 8)], grad=CHROME)
    mid = fx + fw / 2 - 14
    span = bot - top
    c.text(mid - fw * .14, top + span * .17, 'NHL', span * .17, wide=1.3, track=3, shear=.22)
    c.text(mid, top + span * .52, 'HITZ', span * .50, wide=1.12, shear=.22)
    c.text(mid + fw * .20, top + span * .86, 'PRO', span * .22, (150, 214, 255), wide=1.3, track=3, shear=.22)
    # the crimson tag of the menus' selected row
    ty = bot + h * .10
    c.poly([(fx + 10, ty - 17), (fx + fw * .62, ty - 17), (fx + fw * .62 - 14, ty + 17), (fx - 4, ty + 17)],
           grad=[(0, CRIMSON0), (1, CRIMSON1)])
    c.text(fx + fw * .31, ty, 'PC RECOMPILATION', 19, GOLD, wide=1.08)
    if tagline:
        c.text(fx + fw * .40, ty + 42, 'Original Xbox NHL Hitz Pro, native on Windows and Linux', 15.5, TEXT, 'Regular')
    size = h * .56
    icon = Image.open(ICON).convert('RGBA').resize((round(size * c.s),) * 2, Image.LANCZOS)
    c.im.alpha_composite(icon, (round((cx - size / 2) * c.s), round((cy - size / 2) * c.s)))
    c.line([(0, h - 1.5), (w, h - 1.5)], EDGE, 1.5, 90)
    return c.im.resize((w, h), Image.LANCZOS).convert('RGB')


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    banner(1280, 400).save(OUT / 'header.png', optimize=True)
    banner(1280, 640).save(OUT / 'social-preview.png', optimize=True)
    cover = side().convert('RGB')                       # 410 x 785, the Setup cover
    capsule = Image.new('RGB', (600, 900), (9, 15, 31))
    capsule.paste(cover.resize((470, 900), Image.LANCZOS), (65, 0))
    # fill the sides with the cover's own edge colours, blurred out
    left = cover.crop((0, 0, 6, 785)).resize((65, 900), Image.BILINEAR)
    right = cover.crop((404, 0, 410, 785)).resize((65, 900), Image.BILINEAR)
    capsule.paste(left, (0, 0)); capsule.paste(right, (535, 0))
    capsule.save(OUT / 'capsule.png', optimize=True)
    Image.open(ICON).convert('RGBA').resize((512, 512), Image.LANCZOS).save(OUT / 'icon-512.png', optimize=True)
    print('wrote the store art to', OUT)


if __name__ == '__main__':
    main()
