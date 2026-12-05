#!/usr/bin/env python3
"""NHL Hitz Pro - Settings (Linux port of native/config/config.c).
Reads and writes the same settings.ini the Linux game uses:
<install folder>/data/settings.ini (NHLHITZPRO_DATA; older versions used ~/.local/share/nhlhitzpro),
sections [display] and [textures], and keymap.ini beside it ([keys], Windows virtual-key codes,
the same file config.exe writes; overrides/keyboard.c reads it). play.sh leaves these to the game,
which reads them at start-up."""
import os, configparser, tkinter as tk
from tkinter import messagebox
import nhl_ui_tk as ui

def ini_path(name="settings.ini"):
    # the portable data folder (<install folder>/data) when the launcher set it, else the old place
    portable = os.environ.get("NHLHITZPRO_DATA")
    if portable:
        return os.path.join(portable, name)
    base = os.environ.get("XDG_DATA_HOME") or os.path.join(os.path.expanduser("~"), ".local", "share")
    return os.path.join(base, "nhlhitzpro", name)

# Controls: native/overrides/nhl_keymap.h (id, label, key, alternate key), Windows VK codes, 0 = none.
KEYMAP = [
    ("dpad_up", "D-pad up", 0x26, 0), ("dpad_down", "D-pad down", 0x28, 0),
    ("dpad_left", "D-pad left", 0x25, 0), ("dpad_right", "D-pad right", 0x27, 0),
    ("start", "Start", 0x0D, 0), ("back", "Back", 0x08, 0),
    ("lthumb", "Left stick click", 0x10, 0), ("rthumb", "Right stick click", 0x11, 0),
    ("a", "A", ord("Z"), 0), ("b", "B", ord("X"), 0), ("x", "X", ord("C"), 0), ("y", "Y", ord("V"), 0),
    ("white", "White", ord("Q"), 0), ("black", "Black", ord("E"), 0),
    ("ltrigger", "Left trigger", ord("1"), 0), ("rtrigger", "Right trigger", ord("3"), 0),
    ("lstick_up", "Left stick up", ord("W"), 0x68), ("lstick_down", "Left stick down", ord("S"), 0x62),
    ("lstick_left", "Left stick left", ord("A"), 0x64), ("lstick_right", "Left stick right", ord("D"), 0x66),
    ("rstick_up", "Right stick up", ord("I"), 0), ("rstick_down", "Right stick down", ord("K"), 0),
    ("rstick_left", "Right stick left", ord("J"), 0), ("rstick_right", "Right stick right", ord("L"), 0),
]
# Tk keysym -> the VK the game sees for that key. Mirrors xbox_InputSdlKeyToVk (keyboard_sdl.c):
# SDL keycodes follow the layout like Tk keysyms do, and Shift/Ctrl/Alt are one VK for either side.
_VK = {"Return": 0x0D, "KP_Enter": 0x0D, "BackSpace": 0x08, "Shift_L": 0x10, "Shift_R": 0x10,
       "Control_L": 0x11, "Control_R": 0x11, "Alt_L": 0x12, "Alt_R": 0x12, "ISO_Level3_Shift": 0x12,
       "Meta_L": 0x12, "Meta_R": 0x12, "Super_L": 0x5B, "Super_R": 0x5C,
       "Up": 0x26, "Down": 0x28, "Left": 0x25, "Right": 0x27, "Tab": 0x09, "ISO_Left_Tab": 0x09,
       "Escape": 0x1B, "space": 0x20, "Pause": 0x13, "Caps_Lock": 0x14, "Prior": 0x21, "Next": 0x22,
       "End": 0x23, "Home": 0x24, "Insert": 0x2D, "Delete": 0x2E,
       "KP_Multiply": 0x6A, "KP_Add": 0x6B, "KP_Subtract": 0x6D, "KP_Decimal": 0x6E, "KP_Delete": 0x6E,
       "KP_Separator": 0x6E, "KP_Divide": 0x6F,
       "semicolon": 0xBA, "colon": 0xBA, "equal": 0xBB, "plus": 0xBB, "comma": 0xBC, "less": 0xBC,
       "minus": 0xBD, "underscore": 0xBD, "period": 0xBE, "greater": 0xBE, "slash": 0xBF, "question": 0xBF,
       "grave": 0xC0, "asciitilde": 0xC0, "bracketleft": 0xDB, "braceleft": 0xDB, "backslash": 0xDC, "bar": 0xDC,
       "bracketright": 0xDD, "braceright": 0xDD, "apostrophe": 0xDE, "quotedbl": 0xDE,
       "exclam": 0x31, "at": 0x32, "numbersign": 0x33, "dollar": 0x34, "percent": 0x35,
       "asciicircum": 0x36, "ampersand": 0x37, "asterisk": 0x38, "parenleft": 0x39, "parenright": 0x30}
# SDL gives the keypad's digit keycodes whatever Num Lock says; Tk gives the navigation names when it is off.
for _i, _n in enumerate(["Insert", "End", "Down", "Next", "Left", "Begin", "Right", "Home", "Up", "Prior"]):
    _VK["KP_%d" % _i] = 0x60 + _i; _VK["KP_" + _n] = 0x60 + _i
for _i in range(1, 13): _VK["F%d" % _i] = 0x6F + _i

def keysym_vk(sym):
    if len(sym) == 1 and sym.isascii() and sym.isalnum(): return ord(sym.upper())
    return _VK.get(sym, 0)

_NAMES = {0x0D: "Enter", 0x08: "Backspace", 0x10: "Shift", 0x11: "Ctrl", 0x12: "Alt", 0x26: "Up", 0x28: "Down",
          0x25: "Left", 0x27: "Right", 0x09: "Tab", 0x1B: "Esc", 0x20: "Space", 0x13: "Pause", 0x14: "Caps Lock",
          0x21: "Page Up", 0x22: "Page Down", 0x23: "End", 0x24: "Home", 0x2D: "Insert", 0x2E: "Delete",
          0x6A: "Num *", 0x6B: "Num +", 0x6D: "Num -", 0x6E: "Num Del", 0x6F: "Num /", 0xBA: ";", 0xBB: "=",
          0xBC: ",", 0xBD: "-", 0xBE: ".", 0xBF: "/", 0xC0: "`", 0xDB: "[", 0xDC: "\\", 0xDD: "]", 0xDE: "'",
          0x5B: "Left Windows", 0x5C: "Right Windows"}

def key_name(vk):
    if not vk: return "(none)"
    if vk in _NAMES: return _NAMES[vk]
    if 0x30 <= vk <= 0x39 or 0x41 <= vk <= 0x5A: return chr(vk)
    if 0x60 <= vk <= 0x69: return "Num %d" % (vk - 0x60)
    if 0x70 <= vk <= 0x7B: return "F%d" % (vk - 0x6F)
    return "Key %d" % vk

T_RES = ["1x  640x480 (Native)", "2x  1280x960", "3x  1920x1440", "4x  2560x1920", "5x  3200x2400"]
T_OFFON = ["Off", "On"]
T_STRETCH = ["Off (keeps shape)", "On (fills window)"]
T_ASPECT = ["Auto (match screen)", "4:3 (original)", "16:9 widescreen", "16:10 widescreen", "21:9 ultrawide"]
T_FPS = ["30", "60 (original)", "120", "144", "240"]
T_ANISO = ["Off", "2x", "4x", "8x", "16x"]
V_RES = [1, 2, 3, 4, 5]; V_OFFON = [0, 1]; V_FPS = [30, 60, 120, 144, 240]; V_ANISO = [1, 2, 4, 8, 16]; V_ASPECT = [4, 0, 1, 2, 3]   # 4 = Auto, the default
# label, key, texts, values, default index, available on Linux
VIDEO = [
    ("Render scale", "resolution_scale", T_RES, V_RES, 0, True),
    ("Fullscreen", "fullscreen", T_OFFON, V_OFFON, 1, True),
    ("Aspect ratio", "aspect", T_ASPECT, V_ASPECT, 0, True),
    ("Stretch image", "stretch", T_STRETCH, V_OFFON, 0, True),
    ("VSync", "vsync", T_OFFON, V_OFFON, 0, True),
    ("Frame rate", "frame_rate", T_FPS, V_FPS, 1, True),
    ("SMAA anti-aliasing", "smaa", T_OFFON, V_OFFON, 0, True),
    ("Anisotropic filter", "anisotropy", T_ANISO, V_ANISO, 0, True),
    ("Check for updates", "update:check", T_OFFON, V_OFFON, 1, True),     # [update] check; not in the F1 menu
]


def section_key(key):
    """settings.ini section and key of a VIDEO row: [display] unless the key is "section:key"."""
    return tuple(key.split(":", 1)) if ":" in key else ("display", key)
TEX = [("enabled", "Hi-res textures", 0), ("rink", "Rink", 1), ("logos", "Logos", 1),
       ("jerseys", "Jerseys", 1), ("glow", "Glow", 1), ("other", "Other", 1)]
TEX_NOTE = ["", "ice, boards, glass, center-ice logo", "team and league art", "jerseys, numbers, names",
            "lights and spotlights", "faces, arena details, the rest"]
TEX_URL = "https://github.com/dalves408/nhlhitzpro-recomp/releases/tag/textures-2"
VIDEO_HELP = ["The size the game is drawn at. 1x is the Xbox's 640x480.", "Starts the game in a full-screen window.",
              "Widescreen shows more rink. Menus keep their shape.",
              "Fills the window instead of keeping the picture's shape.", "Waits for the screen, which stops tearing.",
              "Above 60 the game is smoother at the same speed.", "Smooths jagged edges (SMAA, Ultra quality).",
              "Keeps the ice and boards sharp at an angle.", "Once a day at start-up; asks before it updates."]
# The controls page, as native/ui/nhl_ui.c: heading, keymap id, button badge, label with the puck, without it
_LEFT = [("MOVE", "lstick_up", "", "Move up", ""), ("", "lstick_down", "", "Move down", ""),
         ("", "lstick_left", "", "Move left", ""), ("", "lstick_right", "", "Move right", ""),
         ("STICK HANDLE", "rstick_up", "", "Stick up", ""), ("", "rstick_down", "", "Stick down", ""),
         ("", "rstick_left", "", "Stick left", ""), ("", "rstick_right", "", "Stick right", ""),
         ("COACHING", "dpad_up", "", "D-pad up", ""), ("", "dpad_down", "", "D-pad down", ""),
         ("", "dpad_left", "", "D-pad left", ""), ("", "dpad_right", "", "D-pad right", "")]
_RIGHT = [("ON THE ICE", "a", "A", "Pass", "Select player"), ("", "x", "X", "Shoot", "Stick check"),
          ("", "b", "B", "Guard puck", "Body check"), ("", "y", "Y", "Deke", ""), ("", "rtrigger", "R", "Turbo", ""),
          ("", "ltrigger", "L", "Dump puck", "Block puck"), ("", "rthumb", "RS", "Alternate shot", ""),
          ("", "lthumb", "LS", "Left stick click", ""), ("MENUS", "start", "ST", "Pause menu", ""),
          ("", "back", "BK", "Player lock", ""), ("", "white", "W", "White button", ""),
          ("", "black", "BL", "Black / help", "")]
CONTROLS = _LEFT + _RIGHT
PAGES = ["VIDEO", "CONTROLS", "TEXTURES"]

def nearest(values, v):
    if v is None: return None
    return min(range(len(values)), key=lambda i: abs(values[i] - v))

class App:
    """config.exe's screen on a Tk canvas. sel: -1 the tabs, 0.. a row (controls: CONTROLS index), then the buttons."""

    def __init__(self, root):
        self.root = root
        root.title("NHL Hitz Pro - Settings")
        root.resizable(False, False)
        # Prefer the Pro icon shipped beside the settings app / install folder.
        here = os.path.dirname(os.path.abspath(__file__))
        for candidate in (
            os.path.join(here, "icon.png"),
            os.path.join(here, "icons", "nhlhitzpro-64.png"),
            os.path.join(here, "..", "native", "resources", "nhl_hitz_pro.png"),
            os.path.expanduser("~/.local/share/icons/hicolor/64x64/apps/nhlhitzpro.png"),
        ):
            if os.path.isfile(candidate):
                try:
                    self._icon = tk.PhotoImage(file=candidate); root.iconphoto(True, self._icon)
                except tk.TclError:
                    continue
                break
        # sized for the screen's DPI, never larger than the screen
        ui.use_theme()                  # light, or the game's navy when the desktop is in dark mode
        scale = max(1.0, root.winfo_fpixels("1i") / 96.0)
        scale = min(scale, root.winfo_screenwidth() * 0.95 / 960, root.winfo_screenheight() * 0.88 / 640)
        self.canvas = tk.Canvas(root, width=int(960 * scale), height=int(640 * scale), highlightthickness=0,
                                bg=ui.hx(ui.NAVY1))
        self.canvas.pack()
        self.kit = ui.Kit(self.canvas, scale)
        self.page, self.sel, self.col, self.wait, self.msg, self.dirty = 0, 0, 0, False, "", False
        self.vsel = [d for (label, key, texts, values, d, ok) in VIDEO]
        self.tex = [d for (key, label, d) in TEX]
        self.keys = {i: [k0, k1] for (i, label, k0, k1) in KEYMAP}
        self.load()
        self.canvas.bind("<Button-1>", lambda e: self.click(e, False))
        self.canvas.bind("<Button-3>", lambda e: self.click(e, True))
        self.canvas.bind("<Motion>", lambda e: self.canvas.config(cursor="hand2" if self.kit.at(e.x, e.y) else ""))
        root.bind_all("<KeyPress>", self.on_key)
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.draw()

    def load(self):
        cp = configparser.ConfigParser(); cp.optionxform = str; cp.read(ini_path())
        for n, (label, key, texts, values, d, ok) in enumerate(VIDEO):
            try: self.vsel[n] = nearest(values, cp.getint(*section_key(key)))
            except Exception: self.vsel[n] = d
            if key == "smaa" and not cp.has_option("display", key) and cp.has_option("display", "msaa"):
                try: self.vsel[n] = 1 if cp.getint("display", "msaa") > 1 else 0   # an older file: any MSAA is SMAA on
                except Exception: pass
            if key == "frame_rate" and cp.has_option("display", key) and not 0 < cp.getint("display", key) <= 240:
                self.vsel[n] = 4      # the old "Uncapped" (0 or 360) is now 240
        for n, (key, label, d) in enumerate(TEX):
            try: self.tex[n] = 1 if cp.getint("textures", key) else 0
            except Exception: self.tex[n] = d
        if self.vsel[0] == 0: self.tex[0] = 0      # item 27: at Render Scale 1x hi-res is off, as in the F1 menu
        km = configparser.ConfigParser(); km.optionxform = str
        try: km.read(ini_path("keymap.ini"))
        except configparser.Error: pass
        for (i, label, k0, k1) in KEYMAP:
            for s, (opt, d) in enumerate(((i, k0), (i + "_alt", k1))):
                try: v = km.getint("keys", opt)
                except Exception: v = -1
                self.keys[i][s] = v if 0 <= v < 256 else d

    # ---- the screen ----
    def rows(self):
        return [len(VIDEO), len(CONTROLS), len(TEX)][self.page]

    def buttons(self):
        return [("DEFAULTS", self.reset), ("SAVE", self.save), ("CLOSE", self.close)] + (
            [("DOWNLOAD THE PACK", self.download)] if self.page == 2 else [])

    def tex_disabled(self, n):
        return self.vsel[0] == 0 or (n > 0 and not self.tex[0])

    def help(self):
        if self.msg: return self.msg
        if self.page == 0:
            return VIDEO_HELP[self.sel] if 0 <= self.sel < len(VIDEO) else "These are also in the game's F1 menu."
        if self.page == 1: return "Click a slot, then press a key. Del clears it."
        if self.vsel[0] == 0: return "Set Render scale to 2x or higher to use the pack."
        return "Changes apply the next time the game starts."

    def draw(self):
        k = self.kit
        k.clear()
        if not self.canvas.find_withtag("static"):     # the backdrop and title never change
            k.background()
            k.titlebar(16, 22, 928, "SETTINGS")
            self.canvas.addtag_all("static")
        k.tabs(22 if self.page == 1 else 150, 104, PAGES, self.page, self.sel < 0, self.set_page)
        if self.page == 1:
            self.draw_controls()
        else:
            k.panel(150, 150, 810, 168 + len(VIDEO) * 38 if self.page == 0 else 540)
            if self.page == 0:
                for n, (label, key, texts, values, d, ok) in enumerate(VIDEO):
                    k.row(162, 160 + n * 38, 800, 34, label, texts[self.vsel[n]] if ok else "Not on Linux",
                          self.sel == n, not ok, select=lambda n=n: self.select(n),
                          change=lambda d, n=n: self.change(n, d))
            else:
                for n, (key, label, d) in enumerate(TEX):
                    value = "Needs 2x or higher" if n == 0 and self.vsel[0] == 0 else "On" if self.tex[n] else "Off"
                    k.row(162, 164 if n == 0 else 250 + (n - 1) * 40, 800, 36 if n == 0 else 34, label, value,
                          self.sel == n, self.tex_disabled(n), note=TEX_NOTE[n],
                          select=lambda n=n: self.select(n), change=lambda d, n=n: self.change(n, d))
                k.section(186, 232, 786, "WHICH TEXTURES")
                k.button(330, 478, 630, 514, "DOWNLOAD THE PACK", self.download,
                         selected=self.sel == len(TEX) + 3)
        k.footer(22, 580, 916, self.help())
        for n, (x0, x1) in enumerate(((522, 640), (650, 746), (756, 852))):
            label, command = self.buttons()[n]
            k.button(x0, 586, x1, 620, label, command, crimson=n == 1 and self.dirty,
                     selected=self.sel == self.rows() + n)

    def draw_controls(self):
        k = self.kit
        k.panel(22, 150, 442, 546)
        k.panel(466, 150, 924, 546)
        y = 164
        for n, (heading, ident, badge, with_, without) in enumerate(CONTROLS):
            right = n >= 12
            if n == 12: y = 164
            if heading:
                if n in (4, 8, 20): y += 9
                k.section(482 if right else 38, y, 910 if right else 428, heading)
                if n == 0:
                    k.text(264, y + 16, "KEY", 9, ui.DIM, anchor="center", shadow=False)
                    k.text(373, y + 16, "ALTERNATE", 9, ui.DIM, anchor="center", shadow=False)
                if n == 12:
                    k.text(666, y + 16, "WITH PUCK / ", 9, ui.FG, anchor="e", shadow=False)
                    k.text(668, y + 16, "WITHOUT", 9, ui.ACCENT, shadow=False)
                y += 23
            colour = ui.ACCENT if self.sel == n else ui.FG
            if not right:
                k.text(46, y + 9.5, with_, 12.5, colour, maxw=160)
            else:
                if badge in ("A", "B", "X", "Y"):
                    k.pad(494, y + 9.5, badge, 9)
                else:
                    k.poly([(486, y + 2), (506, y + 2), (503, y + 17), (483, y + 17)], grad=ui.CHROME)
                    k.text(494, y + 9.5, badge, 8.5, (12, 24, 44), anchor="center", shadow=False)
                w = k.text(514, y + 9.5, with_, 12.5, colour, maxw=200)
                if without:
                    k.text(521 + w, y + 10, without, 10.5, ui.ACCENT, maxw=197 - w)
            for slot in range(2):
                x0, x1 = ((724, 812), (820, 906))[slot] if right else ((214, 314), (322, 424))[slot]
                sel = self.sel == n and self.col == slot
                name = key_name(self.keys[ident][slot]) if self.keys[ident][slot] else ""
                if sel and self.wait: name = "Press a key"
                k.keyslot(x0, y, x1, name, sel, lambda n=n, s=slot: self.begin_wait(n, s))
            y += 23

    # ---- actions ----
    def set_page(self, page):
        self.page = page % 3
        if self.sel >= 0: self.sel = 0
        self.col, self.wait, self.msg = 0, False, ""

    def select(self, n):
        self.sel, self.msg = n, ""

    def change(self, n, step):
        if self.page == 0:
            label, key, texts, values, d, ok = VIDEO[n]
            if not ok: return
            self.vsel[n] = (self.vsel[n] + step) % len(texts)
            if n == 0 and self.vsel[0] == 0: self.tex[0] = 0
        elif self.page == 2:
            if self.tex_disabled(n): return
            self.tex[n] = 0 if self.tex[n] else 1
        else:
            return
        self.sel, self.dirty, self.msg = n, True, ""

    def begin_wait(self, n, slot):
        self.sel, self.col, self.wait = n, slot, True
        self.msg = "Press the new %s  (Esc cancels)." % ("alternate key" if slot else "key")

    def clear_key(self):
        if self.page != 1 or not 0 <= self.sel < len(CONTROLS): return
        self.keys[CONTROLS[self.sel][1]][self.col] = 0
        self.wait, self.dirty, self.msg = False, True, "Cleared."

    def assign(self, keysym):
        if keysym == "Escape": self.wait = False; self.msg = "Cancelled."; return
        vk = keysym_vk(keysym)
        if not vk: self.msg = "The game can't read that key. Press another key."; return
        if vk in (0x70, 0x77, 0x7A, 0x12, 0x5B, 0x5C):
            self.msg = "%s is used by the game itself. Press another key." % key_name(vk); return
        ident, moved = CONTROLS[self.sel][1], False
        for other, slots in self.keys.items():   # a key drives one action: take it from the old one
            for s in range(2):
                if slots[s] == vk and (other, s) != (ident, self.col):
                    slots[s] = 0; moved = moved or other != ident
        self.keys[ident][self.col] = vk
        self.wait, self.dirty = False, True
        self.msg = "%s was moved here from another action." % key_name(vk) if moved else ""

    def click(self, event, right):
        command = self.kit.at(event.x, event.y)
        if self.wait: self.wait, self.msg = False, ""
        if command is None: self.draw(); return
        command()
        if right and self.wait: self.clear_key()      # right click on a key slot clears it
        if self.canvas.winfo_exists(): self.draw()

    def on_key(self, event):
        sym = event.keysym
        if self.wait:
            self.assign(sym); self.draw(); return "break"
        rows, extra = self.rows(), len(self.buttons())
        if sym == "Escape": self.close(); return "break"
        if sym.lower() == "s" and event.state & 4: self.save()
        elif sym in ("Tab", "ISO_Left_Tab"): self.set_page(self.page + (-1 if event.state & 1 else 1))
        elif sym == "Delete": self.clear_key()
        elif self.sel < 0:
            if sym in ("Left", "Right"): self.set_page(self.page + (1 if sym == "Right" else -1))
            elif sym in ("Down", "Return"): self.sel = 0
        elif self.page == 1 and self.sel < rows and sym in ("Up", "Down", "Left", "Right"):
            self.move_key(sym)
        elif sym == "Up": self.sel = rows - 1 if self.sel >= rows else self.sel - 1; self.msg = ""
        elif sym == "Down": self.sel = min(self.sel + 1, rows + extra - 1); self.msg = ""
        elif sym in ("Left", "Right"):
            step = 1 if sym == "Right" else -1
            if self.sel >= rows: self.sel = max(rows, min(self.sel + step, rows + extra - 1))
            else: self.change(self.sel, step)
        elif sym in ("Return", "KP_Enter", "space"):
            if self.sel >= rows: self.buttons()[self.sel - rows][1]()
            elif self.page == 1: self.begin_wait(self.sel, self.col)
            else: self.change(self.sel, 1)
        else:
            return None
        if self.canvas.winfo_exists(): self.draw()
        return "break"

    def move_key(self, sym):
        i, self.msg = self.sel, ""
        if sym == "Up": self.sel = -1 if i in (0, 12) else i - 1
        elif sym == "Down": self.sel = len(CONTROLS) if i in (11, len(CONTROLS) - 1) else i + 1
        elif sym == "Right":
            if self.col == 0: self.col = 1
            elif i < 12: self.sel, self.col = i + 12, 0
        else:
            if self.col == 1: self.col = 0
            elif i >= 12: self.sel, self.col = i - 12, 1

    def download(self):
        os.system("xdg-open " + TEX_URL)
        self.msg = "The download page opened in your browser."

    def reset(self):
        self.wait = False
        if self.page == 0:
            for n, (label, key, texts, values, d, ok) in enumerate(VIDEO):
                if ok: self.vsel[n] = d
            if self.vsel[0] == 0: self.tex[0] = 0
            what = "video settings"
        elif self.page == 1:
            self.keys = {i: [k0, k1] for (i, label, k0, k1) in KEYMAP}; what = "keys"
        else:
            self.tex = [d for (key, label, d) in TEX]
            if self.vsel[0] == 0: self.tex[0] = 0
            what = "texture settings"
        self.dirty, self.msg = True, "Default %s. Save to keep them." % what

    def close(self):
        if self.dirty:
            answer = messagebox.askyesnocancel("NHL Hitz Pro", "Save your changes before closing?", parent=self.root)
            if answer is None: return
            if answer: self.save()
        self.root.destroy()

    def save(self):
        p = ini_path(); os.makedirs(os.path.dirname(p), exist_ok=True)
        cp = configparser.ConfigParser(); cp.optionxform = str; cp.read(p)
        for s in ("display", "textures", "update"):
            if not cp.has_section(s): cp.add_section(s)
        for n, (label, key, texts, values, d, ok) in enumerate(VIDEO):
            if ok: cp.set(*section_key(key), str(values[self.vsel[n]]))
        for n, (key, label, d) in enumerate(TEX): cp.set("textures", key, str(self.tex[n]))
        tmp = p + ".tmp"
        with open(tmp, "w") as f: cp.write(f, space_around_delimiters=False)
        os.replace(tmp, p)
        kp = ini_path("keymap.ini")
        km = configparser.ConfigParser(); km.optionxform = str
        try: km.read(kp)
        except configparser.Error: km = configparser.ConfigParser(); km.optionxform = str
        if not km.has_section("keys"): km.add_section("keys")
        for (i, label, k0, k1) in KEYMAP:
            km.set("keys", i, str(self.keys[i][0])); km.set("keys", i + "_alt", str(self.keys[i][1]))
        with open(kp + ".tmp", "w") as f: km.write(f, space_around_delimiters=False)
        os.replace(kp + ".tmp", kp)
        self.dirty, self.msg = False, "Saved. The game uses this the next time it starts."

if __name__ == "__main__":
    root = tk.Tk(); App(root); root.mainloop()
