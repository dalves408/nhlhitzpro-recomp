# NHL Hitz Pro

<p align="center">
  <img src="docs/images/store/header.png" alt="NHL Hitz Pro for PC: PC recompilation, native on Windows and Linux" width="100%">
</p>

<p align="center">
  <a href="https://github.com/dalves408/nhlhitzpro-recomp/releases/latest"><img src="https://img.shields.io/github/v/release/dalves408/nhlhitzpro-recomp?label=release&color=1e5aa8" alt="Latest release"></a>
  <a href="https://github.com/dalves408/nhlhitzpro-recomp/releases"><img src="https://img.shields.io/github/downloads/dalves408/nhlhitzpro-recomp/total?color=1e5aa8" alt="Downloads"></a>
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-1e5aa8" alt="Windows 10 and 11">
  <img src="https://img.shields.io/badge/Linux-x86--64%20AppImage-1e5aa8" alt="Linux AppImage">
</p>

<p align="center">
  <a href="https://recomplauncher.com/game/nhlhitzpro-recomp"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" alt="Get it on RecompLauncher" height="48"></picture></a>
  <a href="https://decompbuddy.com/games"><img src="https://decompbuddy.com/badge.svg" alt="Listed on Decomp Buddy" height="48"></a>
</p>

A native Windows and Linux build of **NHL Hitz Pro** (original Xbox, 2003, USA release), made by statically recompiling the game with the [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) toolkit. The intro movies, menus, team select and full matches all play, in widescreen, at up to 5x the Xbox's resolution and up to 240 fps, with up to four players on one PC or [online](#play-online), Windows and Linux together.

> [!IMPORTANT]
> This project contains **no game content**. You need your own copy of the **NHL Hitz Pro (USA)** Xbox disc.

## Screenshots

<table>
  <tr>
    <td><img src="docs/images/screenshots/faceoff.jpg" alt="A faceoff seen from above, in 16:9 widescreen"></td>
    <td><img src="docs/images/screenshots/open-ice.jpg" alt="Open play at centre ice"></td>
  </tr>
  <tr>
    <td><img src="docs/images/screenshots/loading.jpg" alt="The matchup screen before a game"></td>
    <td><img src="docs/images/screenshots/title.jpg" alt="The title screen"></td>
  </tr>
</table>

<sub>Windows, 1920x1080, Render Scale 3x, Aspect Ratio Auto (16:9), hi-res texture pack on. The matches are the game's own attract-mode demo.</sub>

## Download

Get the files from the [latest release](https://github.com/dalves408/nhlhitzpro-recomp/releases/latest).

| | File | What it is |
|---|---|---|
| **Windows** | `NHLHitzPro-Setup-1.1.6.exe` | The installer: picks your disc, copies the game files, optional hi-res textures |
| | `NHLHitzPro-v1.1.6-Windows-x64.zip` | For [RecompLauncher](https://recomplauncher.com) |
| **Linux** | `NHLHitzPro-1.1.6-x86_64.AppImage` | The whole game in one file, with its own Setup |
| | `NHLHitzPro-1.1.6-linux-Linux-x64.tar.gz` | For [RecompLauncher](https://recomplauncher.com) |

The Windows installer is not code-signed, so Windows SmartScreen may warn the first time: choose **More info**, then **Run anyway**.

**Other ways to install**

- **[Decomp Buddy](https://decompbuddy.com/games):** lists NHL Hitz Pro and sets it up from your own disc. It downloads the same Setup (Windows) or AppImage (Linux).
- **[RecompLauncher](https://recomplauncher.com/game/nhlhitzpro-recomp):** uses the Windows ZIP and the Linux tar.gz.
- **Arch Linux (AUR):** a community package, [`nhl-hitz-pro-bin`](https://aur.archlinux.org/packages/nhl-hitz-pro-bin), kept by a player (thanks, sxdot). It is not made by this project; report packaging problems to its AUR page.

  ```sh
  paru -S nhl-hitz-pro-bin     # or: yay -S nhl-hitz-pro-bin
  # without an AUR helper:
  git clone https://aur.archlinux.org/nhl-hitz-pro-bin.git && cd nhl-hitz-pro-bin && makepkg -si
  ```

  Then run `nhl-hitz-pro`; the first start asks for your disc and keeps the game in `~/Games/NHL Hitz Pro`.

## Requirements

| | Windows | Linux |
|---|---|---|
| System | Windows 10 or 11, 64-bit | x86-64 with FUSE (any current distribution) |
| Graphics | Any Direct3D 11 GPU from the last decade | OpenGL 3.3 or newer (4.3 is much faster), Mesa or NVIDIA driver |
| CPU | Multi-core (the game's vertex work and audio run on the CPU) | Same |
| Disk | About 2 GB, plus about 5 GB for the optional hi-res texture pack | Same |
| Game | Your own **NHL Hitz Pro (USA)** disc, as an `.iso` / `.xiso` image or a folder with `default.xbe` (other regions are not supported) | Same |

On a laptop with two graphics chips (NVIDIA Optimus, AMD switchable) the Windows game asks for the faster one.

## Installing

**Windows**

1. Run `NHLHitzPro-Setup-1.1.6.exe` and choose where to install. A fresh install suggests `C:\Games\NHL Hitz Pro`; if the game is already installed, its folder is suggested instead.
2. When asked, pick your disc image or folder. Setup checks that it is the supported version and copies the game files it needs (about 1.5 GB).
3. Optionally tick the **hi-res texture pack** task (off by default; see below).
4. Start **NHL Hitz Pro** from the Start menu.

If the game is already installed, Setup shows the installed version and the new one. A different version only updates the program files after you confirm (no disc needed, game files and saves kept); the same version offers Repair or Quit.

The first start shows a short **Preparing Shaders** screen while the shaders the game is known to need are built, so the intro doesn't stutter. Esc or B skips it; later starts don't show it.

**Linux**

Make the AppImage executable (`chmod +x`) and run it. Setup suggests `~/Games/NHL Hitz Pro` (type or browse to another folder, or press "Use this AppImage's folder"), then asks for your disc image or game folder and, if you want, the hi-res texture pack. That folder then holds the whole game: a copy of the AppImage, `texture_pack` and a `data` folder. Open the AppImage in it to play; `--settings` opens the settings app and `--setup` opens Setup again.

<details>
<summary><b>More about the Linux build</b></summary>

The AppImage (about 21 MB) carries its own Python and Tk, 7-Zip, SDL3 and the libraries it needs, so nothing has to be installed from your distribution except the graphics driver and FUSE, which every AppImage needs (without it, start the file with `APPIMAGE_EXTRACT_AND_RUN=1`). There are no launcher scripts; an application-menu entry is optional.

Controllers go through SDL3, so Xbox, PlayStation, Switch and most other pads work, can be plugged in while the game runs, and rumble. Holding Back (Share) and pressing Start (Options) opens the settings menu; the mouse pointer is hidden over the game. If Steam is running with Steam Input on, it can take a controller away from the game: turn Steam Input off for that controller, or close Steam.

Saves, settings and logs are in the `data` folder beside the AppImage (older files from `~/.local/share/nhlhitzpro` are moved there on the first start). If the game stops or doesn't start, run it from a terminal: it prints the log path and the last lines of the log.

</details>

**Updates.** From 1.1.4 the game looks for a newer release once a day and offers it in its own menu (Update now, Not now, Skip this version), so nothing pops up outside the game. Update now downloads it, checks it against the release and restarts the game; saves, settings and game files stay. It never holds up an offline start, and "Check for updates" in the settings turns it off. RecompLauncher installs are updated by RecompLauncher instead. The AppImage also carries update information for AppImageUpdate.

<details>
<summary><b>Portable install folder</b></summary>

Everything is in the install folder. Saves, settings, the keymap, the shader cache and logs are in its `data` folder, so you can copy, move or back up the game by copying that one folder. There is no uninstaller and nothing in Windows' Installed Apps: to remove the game, delete the folder (and the Start menu and desktop shortcuts, if you made them).

The first time 1.1.0 or newer starts, saves and settings that an older version kept in `%LOCALAPPDATA%\NHLHitzPro` are moved into `data` (the newer copy of a file wins; an older duplicate goes to `data\old-appdata-backup`). If the install folder can't be written to (for example under Program Files), the game falls back to `%LOCALAPPDATA%\NHLHitzPro`.

</details>

## Controls

| | Controller | Keyboard |
|---|---|---|
| Start | Start | Enter |
| A / B / X / Y | A / B / X / Y | Z / X / C / V |
| Move, D-pad | Left stick, D-pad | W A S D, arrow keys |
| Settings menu | Hold Back, press Start | F1 |
| Fullscreen / window | | F11 or Alt+Enter |
| Pause and quit | | Esc |

Up to four controllers work without setup for the four-player game: Xbox 360, Xbox One and Series, PlayStation DualShock 4 and DualSense, Nintendo Switch and most other pads, all through SDL3. They can be plugged in or removed while the game runs, controller N is player N, a pad keeps its player number while it stays plugged in, and rumble works on all of them. The keyboard is an extra input for player 1.

Esc pauses the game (clocks, timers and sound stop) and asks "Do you want to quit?"; No resumes exactly where you left off. In an online game, Esc and F1 open their menus without pausing. The game starts in borderless fullscreen and remembers the last mode you used.

## Play online

Up to four players can play online, each on their own PC or sharing one (Windows or Linux, in any mix). Both PCs run the whole game and only the controller presses travel over the network, so each player sees full quality with no stream in between. Every PC needs the same version: 1.1.6 for three or four players and the phone chat.

1. Everyone installs the same version, then presses **F1** in the game and opens the **ONLINE** tab.
2. Each PC types a name and sets **Players on this PC** (1 to 3) if friends share its controllers. One player chooses **Play as: Host** and **OPEN LOBBY**.
3. The others choose **Play as: Join** and **SEARCH FOR HOST**, which looks on the home network and on [Tailscale](https://tailscale.com), [NetBird](https://netbird.io), Radmin VPN and Hamachi networks. You can also type the host's address. Then **JOIN LOBBY**. A lobby holds up to four players; up to three PCs can join one host.
4. The lobby shows a card for each player. You can chat (keyboard, the controller's letter dial, or your [phone](#chat-from-your-phone)). When everyone is ready, the host picks **START GAME**.

All games restart into the online game, skip the intro movies and meet at the title screen. The host's players come first (player 1, and 2 if they share the PC), then each PC that joined, in order. The host's frame rate setting and saves (rosters, created players, records) are used for the match; the guests' own saves are not changed. You can keep chatting from the ONLINE tab during the game, and messages pop up over the game with the sender's name.

- **Network:** over the internet, the easiest way is for everyone to join the same free VPN network, such as Tailscale. Otherwise the host's UDP port 47610 (changeable on the tab) must be forwarded in their router. Windows may ask to allow the game through the firewall the first time: allow it.
- **If the connection drops:** after 3 seconds a screen shows how long you have been waiting; the game picks up again if the player comes back. If a guest leaves a game with more than two PCs, the others play on after 30 seconds; otherwise you can keep playing on your own or quit.
- F1 and Esc don't pause an online game. **LEAVE ONLINE** on the ONLINE tab goes back to playing offline.

### Chat from your phone

In the lobby or the online game, press **Y** on the controller or click **PHONE** at the top of the chat. A QR code appears: scan it with your phone's camera and the chat opens in the phone's browser, with no app to install. The phone must be on the same home network as the PC (its Wi-Fi). The link carries a code that only works for that PC, and it keeps working when the lobby turns into the game. Press Y or PHONE again to hide the code.

### Streaming

If a friend can't run the game, one PC can run it and stream it: each friend watches the stream while their controller joins the game as player 2, 3 or 4. This was tested with [Sunshine](https://github.com/LizardByte/Sunshine) and [Moonlight](https://moonlight-stream.org), which are free and need no accounts.

**On the PC that runs the game (the host):**

1. Install [Sunshine](https://github.com/LizardByte/Sunshine/releases). On Windows, also install [ViGEmBus](https://github.com/nefarius/ViGEmBus/releases): without it Sunshine can't pass your friends' controllers to the game. On Linux, Sunshine creates the controllers itself. A Linux host needs 1.1.5 or newer: 1.1.4 and earlier on Linux only use controller 1.
2. Open `https://localhost:47990` and choose a Sunshine username and password.
3. Under **Applications**, add the game: name `NHL Hitz Pro`; command `"C:\Games\NHL Hitz Pro\nhl_hitz_pro_recomp.exe"` (or wherever you installed it), with that folder as the working directory. On Linux, the command is the AppImage's full path.

**On each friend's device:**

1. Install [Moonlight](https://moonlight-stream.org) (Windows, macOS, Linux, Steam Deck, Android, iOS and more).
2. Add the host. On the same home network Moonlight finds it by itself. Over the internet, the easiest way is for both of you to join the same [Tailscale](https://tailscale.com) network (free) and add the host by its Tailscale address.
3. Moonlight shows a PIN: the host enters it on Sunshine's **PIN** page. This happens once per device.
4. Connect a controller, then pick **NHL Hitz Pro** in Moonlight.

The host's own controller is player 1 and friends' controllers join after it. The host plays without delay; friends feel their network's delay, so a wired connection and a nearby host help. Other streaming apps, such as Steam Remote Play Together and Parsec, should work the same way, but they haven't been tested.

## Settings

Press **F1** (or hold Back and press Start on controller 1) at any time. The game pauses (except online) and the settings menu opens; changes apply at once and are saved in `data\settings.ini`.

<table>
  <tr>
    <td><img src="docs/images/screenshots/settings-video.jpg" alt="The F1 settings menu, Video page"></td>
    <td><img src="docs/images/screenshots/settings-controls.jpg" alt="The F1 settings menu, Controls page"></td>
  </tr>
  <tr>
    <td align="center"><b>Video</b></td>
    <td align="center"><b>Controls</b> (Tab switches pages; the third, <b>ONLINE</b>, is for <a href="#play-online">online play</a>)</td>
  </tr>
</table>

| Setting | Choices |
|---|---|
| **Render Scale** | 1x (the Xbox's native 640x480) up to 5x (3200x2400), one multiplier for all of the game's drawing |
| **Fullscreen** | On / off |
| **Aspect Ratio** | **Auto** (default: the shape closest to your screen), 4:3 original, 16:9, 16:10 or 21:9. The 3D view gets wider; menus and the HUD keep their proportions. If the shapes differ, the picture is centred with black bars |
| **Stretch image** | Off keeps the chosen shape; on fills the window, stretched |
| **VSync** | On by default: it keeps a fast camera pan smooth. Turn it off to measure frame rates |
| **Frame Rate** | 30, 60, 120, 144 or 240 fps (the intro movies always run at 60) |
| **SMAA anti-aliasing** | On / off: SMAA at its Ultra quality preset smooths jagged edges. A setting of 2x, 4x or 8x MSAA from an older version starts as on |
| **Anisotropic filter** | Off up to 16x |
| **Hi-res textures** | Turns the texture pack on or off while you play |

Use the keyboard (Up/Down, Left/Right, Enter, Esc), the mouse, or controller 1 (D-pad or left stick, A to confirm, B or Start to close); the other controllers do nothing while it is open.

**Settings program:** **NHL Hitz Pro Settings** (`config.exe`, in the install folder and the Start menu) sets the same video options before the game starts. Its **Controls** tab remaps the keyboard: pick an action, click Change key and press the key you want; each action also has an alternate key. Save applies the keys the next time the game starts, and Reset to defaults brings the original layout back. Esc, F11 and Alt+Enter are used by the game itself and can't be assigned. The choices are stored in `data\keymap.ini`.

## Hi-res texture pack

An optional add-on (Revision 2): 6,287 textures redrawn at 4x resolution as BC7 DDS files, including the ice, boards and glass, team logos, jerseys and numbers, and faces. It is on the [textures-2](https://github.com/dalves408/nhlhitzpro-recomp/releases/tag/textures-2) release and takes about 5 GB once installed. The Windows installer's hi-res texture task and the Linux Setup install it, or run the add-on on its own after the game is installed. The 4x pictures are used at **Render Scale 2x or higher**.

<details>
<summary><b>Texture pack details</b></summary>

It needs game version 1.0.9 or newer. The add-on is a small `NHLHitzPro-HiRes-Textures-2-Setup.exe` plus two data files, `texture-01.bin` (about 1 GB) and `texture-02.bin` (about 1.6 GB). For an offline install, put both `.bin` files in the same folder as Setup; otherwise Setup downloads any missing part (it resumes, and checks each part's size and SHA-256 before use). A Revision 1 pack is cleaned up after Revision 2 is installed.

The pack lives in `<install folder>\texture_pack`; pictures placed in `<install folder>\data\texture_pack` override the same texture. A replacement picture is matched by the first 16 hex characters of its file name (a hash of the original texture's pixels) and can be a DDS (BC1, BC2, BC3, BC7 or uncompressed), PNG or BMP of any size. The settings program's **Textures** tab has a master switch and one checkbox per kind (greyed out with a download button when no pack is installed). At Render Scale 1x the switch is dark and the original textures are shown.

</details>

## Logs

Every run writes `data/logs/play.log` in the install folder, with the version, system details, the game's messages and any crash; the previous run is kept as `play.previous.log`. If something goes wrong, attach that file to a [bug report](https://github.com/dalves408/nhlhitzpro-recomp/issues).

## Building from source

The recompiled game code is generated from your own `default.xbe`, so it is not in this repository.

**Requirements:** Windows 10/11 x64, Visual Studio 2022 (Desktop C++ workload, Windows SDK 10.0.26100), CMake 3.20 or newer, Python 3.12 with `pip install -r requirements.txt`, and a fast multi-core CPU (generating and building the code takes a long time).

```powershell
git clone --recurse-submodules https://github.com/dalves408/nhlhitzpro-recomp.git
cd nhlhitzpro-recomp
pip install -r requirements.txt
```

Put your game files in `game_files/` (so that `game_files/default.xbe` exists). `native/build/nhl_import.exe <disc image or folder> game_files` does this from an ISO. Then generate the code and build:

```powershell
python scripts/prepare.py --full
cd native
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config RelWithDebInfo --parallel
```

Run `native\build\RelWithDebInfo\nhl_hitz_pro_recomp.exe` from the `native` folder. For the player build (no logging, data in the install folder's `data` folder, static runtime):

```powershell
cmake -S native -B native/build-release -DNHL_RELEASE=ON
cmake --build native/build-release --config Release --target nhl_hitz_pro_recomp nhl_import
```

<details>
<summary><b>Packaging, debug builds and branches</b></summary>

The installer script is `native/installer/nhl_hitz_pro.iss` (Inno Setup); `scripts/recomplauncher_manifest.py` builds the RecompLauncher ZIP (see `native/RECOMPLAUNCHER.md`). `native/installer/gen_manifest.py` regenerates the list of disc files and the `default.xbe` hash it checks. The texture pack add-on is built from `native/installer/nhl_hitz_pro_textures.iss`; `gen_pack_manifest.py` writes the pack's file list (`manifest.txt`) and the release data (`pack_release.iss`: file name, size, SHA-256 and download address) that the game installer checks. `scripts/make_wizard_art.py` and `scripts/make_store_art.py` draw the installer pictures and the art in `docs/images/store/`.

A normal release writes only `play.log`. When a problem has to be tracked down on someone else's PC, a separate **debug build** of the same game is made: it logs to the install folder's `data\debug`, writes a crash dump and zips it to the Desktop, and the player can press **DEL** to mark a graphical glitch (screenshots, a dump and the log are zipped when the game is closed). It is never part of a release; see `native/DEBUG-BUILD.md`.

Work that is not part of the releases lives on its own branches:

| Branch | What it is |
|---|---|
| `winxp` | A Direct3D 9 / 32-bit port for Windows 7 and XP (test builds only, not released; see `native/DX9-PLAN.md`) |
| `debug-kit` | `xrdbg`, the debug kit above made reusable for other statically recompiled Xbox games (`README.md` and `CUSTOMIZING.md` on that branch) |

</details>

## How it works

1. `scripts/prepare.py` drives the xboxrecomp pipeline over `default.xbe`: parse, disassemble, identify functions, recover calling conventions, lift to C.
2. `scripts/tool_runner.py` wraps each stage and injects this game's hooks while the code is lifted.
3. `native/` is the CMake project. It links the generated C with the toolkit's runtime (kernel, emulated NV2A GPU, audio, input, file system) and adds a Direct3D 11 back end on Windows (`native/src/backend_d3d11.c`) and an OpenGL back end on Linux (`native/src/backend_gl.c`).
4. Online play (`native/src/netplay.c`) is delay-based lockstep: the recompiled game runs on a virtual clock so it is deterministic, both PCs run it, and at each frame they swap only controller input, with a hash of the game state to check they stay in step.

| Path | Contents |
|---|---|
| `scripts/` | Pipeline driver, lift-time hooks, packaging and art scripts |
| `native/` | CMake project, startup code, the D3D11 and OpenGL back ends, project overrides of toolkit files (`native/overrides/`) |
| `native/installer/` | Disc import tool and installer scripts |
| `native/config/` | `config.exe`, the settings program |
| `linux/` | Linux Setup and settings app |
| `docs/images/` | README screenshots and store art |
| `tools/xboxrecomp/` | The toolkit, a git submodule pinned to the tested commit |

## Credits and legal

- [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) by sp00nz and contributors (MIT; some runtime parts LGPL-2.1, see its NOTICE). Some files in `native/overrides/` are modified copies of its files (xemu-derived parts are LGPL-2.1).
- [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro and Diego Gutierrez (MIT): the anti-aliasing shader and its lookup tables, in `native/third_party/smaa/`.
- NHL Hitz Pro is © Midway. This project is not affiliated with or endorsed by Midway, the NHL or the NHLPA, and distributes none of their content. The screenshots show the game running from a user's own disc; the names and logos in them belong to their owners. The banner, icon and installer art were made for this project.
