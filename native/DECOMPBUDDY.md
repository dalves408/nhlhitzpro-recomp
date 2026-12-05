# Decomp Buddy, RecompLauncher and package managers

NHL Hitz Pro is installed four ways. All of them use the same GitHub release, so **release asset names and tags must stay
in the patterns below**: each of these tools finds its download by name.

| Tool | What it downloads | Depends on |
|---|---|---|
| Players (README) | `NHLHitzPro-Setup-<ver>.exe`, `NHLHitzPro-<ver>-x86_64.AppImage` | the names in the README |
| [Decomp Buddy](https://decompbuddy.com/developers) | Windows: the Setup `.exe`. Linux: an asset with `linux` / `.AppImage` in the name | file-name rules below, the README, `.decompbuddy.json` |
| [RecompLauncher](https://recomplauncher.com/sdk) | `NHLHitzPro-v<ver>-Windows-x64.zip`, `NHLHitzPro-<ver>-linux-Linux-x64.tar.gz` (each with `recomplauncher.json`) | `scripts/recomplauncher_manifest.py`, `native/RECOMPLAUNCHER.md` |
| Arch Linux AUR, [`nhl-hitz-pro-bin`](https://aur.archlinux.org/packages/nhl-hitz-pro-bin) (kept by a player, issue #6) | `v<ver>/NHLHitzPro-<ver>-linux-Linux-x64.tar.gz`; unpacks `NHLHitzPro.AppImage`, uses `recomplauncher.json`, `AppRun --data-dir`, `--setup`, `--settings` | tag `v<ver>`, that asset name, the tar.gz contents and those options |

## Decomp Buddy

Decomp Buddy (Tanooki Studios, open source: <https://github.com/TanookiStudios/decomp-buddy>) lists open-source ports and sets them
up from the player's own game files. NHL Hitz Pro is already listed (entry `github:dalves408/nhlhitzpro-recomp` in its
`plans.json`). It does not read a launcher manifest: it picks one release file per computer by **file name**, and its install steps
and facts are written from our README. So:

- **File names** (its rules, decompbuddy.com/developers/naming): Windows = `windows`, `win64`, `win32` in the name or `.exe` / `.msi`;
  Linux x64 = `linux` in the name or `.AppImage` / `.deb` / `.tar.zst`, without `arm64` / `aarch64`. A name matching neither (a bare
  `.zip`) is offered to nobody. Our names already match; do not rename them. (From 1.1.3 the AppImage is
  `NHLHitzPro-<ver>-x86_64.AppImage`, without `linux`, for the AppImage catalog; `.AppImage` still matches.)
- **README:** keep the install steps for each platform clear and current (version, file names, where saves live). It is what their
  install steps are generated from.
- **`.decompbuddy.json`** (top of the repository): claims the listing (Verified Developer badge) and sets the title, description,
  art and install notes shown on the game page. Rules: all fields optional; plain text only (no HTML, no Markdown links, no `<` or
  `>`); title at most 80 characters, description 600, install_notes 1,500; `art` is a path to an image in this repository. A file that
  breaks a rule is ignored as a whole. It is read from the default branch within a day.
- **"Easy Setup"** on their page needs: a ready-made download, at most one file from the player, picked with the program's own file
  picker, and three steps or fewer. Setup (Windows) and the Standalone AppImage (Linux) both ask for the disc image with a file
  picker, so both qualify.
- **After publishing a release:** `python scripts/decompbuddy_ping.py` asks for a check now instead of waiting for the daily one
  (sends only the project link; one check per ten minutes).

## Release checklist (download names)

1. Tag `v<version>`.
2. Assets (from 1.1.3): `NHLHitzPro-Setup-<version>.exe`, `NHLHitzPro-v<version>-Windows-x64.zip`,
   `NHLHitzPro-<version>-x86_64.AppImage`, `NHLHitzPro-<version>-linux-Linux-x64.tar.gz` (keep this one's name: the AUR
   package downloads it). Build the Linux assets on Ubuntu 22.04 (glibc 2.35): the AppImage catalog
   (appimage.github.io) tests on the oldest supported Ubuntu LTS, and the builder stops if a file needs a newer glibc.
   From 1.1.4 also `NHLHitzPro-<version>-x86_64.AppImage.zsync` (the builder makes it; AppImageUpdate and other
   AppImage tools find it through the update information in the AppImage, `gh-releases-zsync|...|latest|...`).
3. The game's own update offer reads the **latest** release: on Windows it needs `NHLHitzPro-Setup-<version>.exe`, on
   Linux `NHLHitzPro-<version>-x86_64.AppImage`, each with GitHub's SHA-256 digest (every upload has one). Publish the
   release as Latest only once all its assets are uploaded.
4. Update the version and file names in the README.
5. `python scripts/decompbuddy_ping.py`.
6. The AUR package is updated by its maintainer (it pins each release's checksum).
