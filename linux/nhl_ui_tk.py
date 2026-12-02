"""The game's menu look on a Tk canvas, for the Linux settings program and Setup: the colours, shapes and layout
units of native/ui/nhl_ui.c (the Windows and in-game menus). Tk has no transparency or smooth edges, so panels are
solid and gradients are drawn a line at a time."""
import math
import tkinter.font

NAVY0, NAVY1 = (22, 38, 72), (9, 15, 31)
ICE, ICE2 = (86, 142, 184), (48, 88, 138)
PANEL = [(0, (23, 89, 142)), (1, (12, 49, 96))]
EDGE = (96, 190, 240)
CHROME = [(0, (252, 253, 254)), (.45, (176, 184, 192)), (.55, (118, 127, 137)), (1, (214, 219, 224))]
BAND = [(0, (40, 112, 200)), (.5, (20, 70, 150)), (1, (8, 26, 72))]
CRIMSON = [(0, (150, 22, 52)), (.55, (112, 14, 44)), (1, (74, 10, 32))]
BLUE = [(0, (36, 108, 164)), (1, (10, 42, 82))]
GOLD, WHITE, TEXT, DIM = (246, 226, 106), (246, 249, 252), (204, 220, 234), (122, 150, 178)
WELL, WELLEDGE, ROW = (5, 24, 52), (48, 118, 170), (13, 55, 100)
PADS = {'A': (88, 176, 52), 'B': (190, 42, 40), 'X': (44, 88, 190), 'Y': (222, 178, 32), '': (22, 22, 24)}
FAMILY = 'DejaVu Sans'


def hx(c):
    return '#%02x%02x%02x' % tuple(c)


def stop(g, t):
    for (a, ca), (b, cb) in zip(g, g[1:]):
        if t <= b:
            u = (t - a) / max(1e-6, b - a)
            return tuple(int(ca[i] + (cb[i] - ca[i]) * u) for i in range(3))
    return g[-1][1]


class Kit:
    """Draws on a canvas in layout units (s pixels each) and remembers what can be clicked."""

    def __init__(self, canvas, scale=1.0):
        self.cv, self.s = canvas, scale
        self.hits = []
        self._fonts = {}

    def clear(self):
        """Removes everything but what is tagged 'static' (the backdrop, drawn once: it is half the lines)."""
        self.cv.delete('!static')
        self.hits = []

    def hit(self, x0, y0, x1, y1, command):
        self.hits.append((x0 * self.s, y0 * self.s, x1 * self.s, y1 * self.s, command))

    def at(self, px, py):
        """The command under a pointer position; the last one added wins."""
        for x0, y0, x1, y1, command in reversed(self.hits):
            if x0 <= px < x1 and y0 <= py < y1:
                return command
        return None

    # ---- shapes ----
    def poly(self, pts, fill=None, grad=None, edge=None, width=1):
        p = [(x * self.s, y * self.s) for x, y in pts]
        flat = [v for q in p for v in q]
        if grad:
            top, bottom = min(q[1] for q in p), max(q[1] for q in p)
            for y in range(int(top), int(math.ceil(bottom))):
                mid, xs = y + .5, []
                for (ax, ay), (bx, by) in zip(p, p[1:] + p[:1]):
                    if (ay <= mid) != (by <= mid):
                        xs.append(ax + (mid - ay) * (bx - ax) / (by - ay))
                xs.sort()
                colour = hx(stop(grad, (mid - top) / max(1, bottom - top)))
                for a, b in zip(xs[::2], xs[1::2]):
                    self.cv.create_line(round(a), y, round(b), y, fill=colour)
        elif fill:
            self.cv.create_polygon(flat, fill=hx(fill), outline='')
        if edge:
            self.cv.create_polygon(flat, fill='', outline=hx(edge), width=max(1, round(width * self.s)))

    def line(self, x0, y0, x1, y1, colour, width=1):
        self.cv.create_line(x0 * self.s, y0 * self.s, x1 * self.s, y1 * self.s, fill=hx(colour),
                            width=max(1, round(width * self.s)))

    def circle(self, cx, cy, r, fill=None, edge=None, width=1):
        s = self.s
        self.cv.create_oval((cx - r) * s, (cy - r) * s, (cx + r) * s, (cy + r) * s,
                            fill=hx(fill) if fill else '', outline=hx(edge) if edge else '',
                            width=max(1, round(width * s)))

    def font(self, size, bold):
        key = (max(7, round(size * self.s)), bold)
        if key not in self._fonts:
            self._fonts[key] = tkinter.font.Font(root=self.cv, family=FAMILY, size=-key[0],
                                                 weight='bold' if bold else 'normal')
        return self._fonts[key]

    def text(self, x, y, s, size, colour=WHITE, bold=True, anchor='w', shadow=True, maxw=0):
        """y is the middle of the line; maxw shrinks the text to fit. Returns the width."""
        font = self.font(size, bold)
        while maxw and size > 7 and font.measure(s) > maxw * self.s:
            size -= .5
            font = self.font(size, bold)
        if shadow:
            d = max(1, 2 * size / 24 * self.s)
            self.cv.create_text(x * self.s + d, y * self.s + d, text=s, font=font, fill='#000612', anchor=anchor)
        self.cv.create_text(x * self.s, y * self.s, text=s, font=font, fill=hx(colour), anchor=anchor)
        return font.measure(s) / self.s

    # ---- parts ----
    def background(self, w=960, h=640):
        self.poly([(0, 0), (w, 0), (w, h), (0, h)],
                  grad=[(0, ICE), (.13, ICE2), (.135, NAVY0), (.55, NAVY1), (.88, NAVY0), (.885, ICE2), (1, ICE)])
        for r, wd, colour in ((.62, 22, (22, 37, 66)), (.48, 3, (42, 66, 100)), (.80, 3, (32, 52, 84))):
            self.circle(w * .70, h * .50, h * r, edge=colour, width=wd)
        # Tk has no transparency: the ice bands go over the rings
        self.poly([(0, 0), (w, 0), (w, h * .135), (0, h * .135)], grad=[(0, ICE), (1, ICE2)])
        self.poly([(0, h * .885), (w, h * .885), (w, h), (0, h)], grad=[(0, ICE2), (1, ICE)])
        for y in (.150, .165, .850, .868):
            self.line(0, h * y, w, h * y, (74, 112, 156))

    def titlebar(self, x, y, w, title, size=30):
        self.poly([(x + 34, y + 14), (x + w - 92, y + 14), (x + w - 118, y + 54), (x + 54, y + 54)], grad=BAND)
        self.poly([(x, y), (x + w - 130, y), (x + w - 112, y - 8), (x + w, y - 8), (x + w, y + 8), (x + w - 70, y + 8),
                   (x + w - 106, y + 62), (x + w - 210, y + 62), (x + w - 200, y + 52), (x + w - 112, y + 52),
                   (x + w - 82, y + 8), (x + w - 124, y + 8), (x + w - 132, y + 13), (x + 20, y + 13),
                   (x + 44, y + 54), (x + 30, y + 54)], grad=CHROME, edge=(60, 68, 80))
        self.text(x + 62, y + 35, title, size, maxw=w - 190)

    def panel(self, x0, y0, x1, y1):
        k = 14
        outline = [(x0, y0), (x1 - k, y0), (x1, y0 + k), (x1, y1), (x0, y1)]
        self.poly(outline, grad=PANEL)
        self.poly(outline, edge=EDGE)
        self.poly([(x1 + 3, y0 + k + 4), (x1 + 10, y0 + k + 12), (x1 + 10, y1 - 26), (x1 + 3, y1 - 18)], grad=CHROME)

    def pad(self, cx, cy, key, r=12):
        colour = PADS[key]
        self.circle(cx + 1, cy + 2, r + 1, fill=(0, 0, 0))
        self.circle(cx, cy, r, fill=colour, edge=(8, 10, 12))
        if key:
            self.text(cx, cy, key, r * 1.2, (12, 40, 8) if key in 'AY' else (250, 250, 250), anchor='center',
                      shadow=False)
        else:
            self.circle(cx - r * .3, cy - r * .35, r * .22, fill=(150, 156, 166))

    def footer(self, x, y, w, help_text, help_width=414):
        self.poly([(x + 26, y + 6), (x + w - 130, y + 6), (x + w - 150, y + 32), (x, y + 32)],
                  grad=[(0, (22, 74, 110)), (1, (8, 30, 52))])
        self.poly([(x + 24, y), (x + w, y), (x + w, y + 8), (x + 30, y + 8), (x + 10, y + 30), (x + w - 150, y + 30),
                   (x + w - 120, y + 14), (x + w, y + 14), (x + w, y + 40), (x + w - 160, y + 40),
                   (x + w - 166, y + 36), (x - 6, y + 36)], grad=CHROME, edge=(60, 68, 80))
        self.pad(x + 56, y + 20, '', 11)
        self.text(x + 76, y + 19, help_text, 12.5, TEXT, bold=False, shadow=False, maxw=help_width)

    def tabs(self, x, y, names, active, focused, command):
        for i, name in enumerate(names):
            w = self.font(14, True).measure(name) / self.s + 40
            p = [(x + 12, y), (x + w, y), (x + w - 12, y + 30), (x, y + 30)]
            if i == active:
                self.poly(p, grad=CHROME, edge=GOLD if focused else WHITE, width=2 if focused else 1)
                self.text(x + w / 2, y + 15, name, 14, (10, 28, 60), anchor='center', shadow=False)
            else:
                self.poly(p, grad=[(0, (26, 84, 130)), (1, (10, 40, 72))], edge=(60, 130, 180))
                self.text(x + w / 2, y + 15, name, 14, TEXT, anchor='center')
            self.hit(x, y, x + w, y + 30, lambda i=i: command(i))
            x += w + 4

    def row(self, x0, y, x1, h, label, value, selected=False, disabled=False, note=None, select=None, change=None):
        mid = y + h / 2
        bx0, bx1 = x1 - (x1 - x0) * .44, x1 - 20
        colour = GOLD if selected else DIM if disabled else WHITE
        if selected:
            self.poly([(x0 + 18, y + 2), (x1 - 8, y + 2), (x1 - 17, y + h - 2), (x0 + 18, y + h - 2)], grad=CRIMSON)
            self.pad(x0 + 20, mid, 'A', 13)
            self.poly([(x0 + 14, y - 1), (x0 + 26, y - 1), (x0 + 20, y - 7)], fill=(200, 214, 226))
            self.poly([(x0 + 14, y + h + 1), (x0 + 26, y + h + 1), (x0 + 20, y + h + 7)], fill=(200, 214, 226))
        else:
            self.poly([(x0 + 40, y + 2), (x1 - 12, y + 2), (x1 - 12, y + h - 2), (x0 + 40, y + h - 2)], fill=ROW)
        lw = self.text(x0 + 48, mid, label, 15.5, colour, maxw=bx0 - x0 - 60)
        if note:
            nx = max(x0 + 150, x0 + 48 + lw + 16)
            self.text(nx, mid + 1, note, 11, TEXT if selected else DIM, bold=False, shadow=False, maxw=bx0 - nx - 8)
        if select:
            self.hit(x0, y, x1, y + h, select)
        box = [(bx0, y + 4), (bx1, y + 4), (bx1 - 7, y + h - 4), (bx0, y + h - 4)]
        self.poly(box, fill=(34, 14, 40) if selected else WELL, edge=GOLD if selected else WELLEDGE)
        if change and not disabled:
            arrow = GOLD if selected else EDGE
            self.poly([(bx0 + 9, mid), (bx0 + 17, mid - 6), (bx0 + 17, mid + 6)], fill=arrow)
            self.poly([(bx1 - 14, mid), (bx1 - 22, mid - 6), (bx1 - 22, mid + 6)], fill=arrow)
            self.hit(bx0, y, bx0 + 30, y + h, lambda: change(-1))
            self.hit(bx0 + 30, y, bx1, y + h, lambda: change(1))
        self.text((bx0 + bx1) / 2 - 3, mid, value, 13.5, colour, anchor='center', maxw=bx1 - bx0 - 52)

    def button(self, x0, y0, x1, y1, label, command, crimson=False, selected=False):
        p = [(x0 + 10, y0), (x1, y0), (x1 - 10, y1), (x0, y1)]
        self.poly(p, grad=CRIMSON if crimson else BLUE)
        self.poly(p, edge=GOLD if selected else (236, 130, 150) if crimson else EDGE, width=2.4 if selected else 1)
        self.text((x0 + x1) / 2, (y0 + y1) / 2, label, 13.5, GOLD if selected or crimson else WHITE, anchor='center',
                  maxw=x1 - x0 - 20)
        self.hit(x0, y0, x1, y1, command)

    def section(self, x0, y, x1, label):
        n = self.text(x0, y, label, 13)
        self.line(x0 + n + 12, y + 1, x1, y + 1, EDGE)

    def keyslot(self, x0, y, x1, name, selected, command):
        p = [(x0 + 5, y), (x1, y), (x1 - 5, y + 19), (x0, y + 19)]
        if selected:
            self.poly(p, grad=CRIMSON, edge=GOLD, width=1.6)
        else:
            self.poly(p, fill=WELL, edge=WELLEDGE)
        self.text((x0 + x1) / 2, y + 9.5, name or '-', 11, GOLD if selected else WHITE if name else DIM,
                  anchor='center', shadow=False, maxw=x1 - x0 - 10)
        self.hit(x0, y - 2, x1, y + 21, command)
