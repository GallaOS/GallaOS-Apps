# Ketchup

Ketchup is the apps repository for [GallaOS](https://github.com/GallaOS/GallaOS), each app in its own folder, in Mustard's style
(240x240 integer-scaled canvas, built-in pixel font, ROMS:/galla/colorscheme theme, pad mapping from
ROMS:/galla/inputmap). Apps appear under **Applications** in the launcher.

## Galla Xplorer (`xplorer/`)

File explorer for the **GALLA** (boot) and **ROMS** partitions.

| Button | Action |
|---|---|
| D-pad / L / R | move / page up and down |
| A | open folder, view text file, show properties for other files |
| B | up one folder (exits from the drive list) |
| Y | mark / unmark (several files at once) |
| X | menu: Copy, Cut, Paste, Delete, Rename, New folder, Properties, Select all, Show hidden, Sort by |
| Start | select all / clear marks |

- Copy, move and delete work on whole folders and across partitions; B cancels a running operation.
- Names that already exist get " (copy)" appended on paste, nothing is overwritten.
- GALLA is mounted read-only. The first change there asks for confirmation, remounts it writable,
  and locks it again when you go back to the drive list or exit.
- Text viewer for config, log, script and list files (first 512 KB).

### Zip files

Press **A** on a `.zip` to open it like a folder (no extraction needed):

| Button | Action |
|---|---|
| D-pad / L / R | move / page up and down |
| A | open folder, view a text file inside the zip, properties for other files |
| B | up one folder (leaves the zip from the top) |
| Y / Start | mark / unmark, select all |
| X | menu: Extract this / Extract marked, Extract all, Properties, Select all, Sort by |

- Everything is extracted into a **new folder named after the zip**, next to it (`Game.zip` -> `Game/`; an existing
  name gets " (copy)"). Marked folders bring their contents; B cancels, and a progress bar shows the size done.
- **Extract here** in the normal X menu does the whole zip without opening it.
- Names that would escape the folder (`../x`, `/x`) are skipped and reported; `\` becomes `/`, and characters that
  FAT/exFAT cannot store (`: * ? " < > |`) become `_`. Encrypted entries and unusual compression methods are skipped.
- The space is checked before extracting. Damaged entries (bad CRC) are reported and the rest still comes out.
- Zips on GALLA ask before unlocking the boot partition, like any other change there.
- Reading uses the vendored [miniz](https://github.com/richgel999/miniz) (`xplorer/src/miniz.c`, MIT, see `LICENSE.miniz`).
- Settings (hidden files, sort) are kept in `ROMS:/galla/xplorer.cfg`.

### Install into the image

From the GallaOS repo: `git apply integration/GallaOS-add-xplorer.patch` (adds the Buildroot package, enables it
in `galla_defconfig`, and makes `S30galla-roms` copy `Galla Xplorer.sh` into `ROMS:/galla/apps`). Then rebuild.

### Install on a running device (no rebuild)

Build for aarch64 against the image's SDL2 (`make CC=aarch64-linux-gnu-gcc` also builds `miniz.c`), then copy to the ROMS partition:

    ROMS:/galla/apps/Galla Xplorer.sh               (from xplorer/galla-xplorer.sh)
    ROMS:/galla/apps/galla-xplorer/galla-xplorer    (the binary)

### Build / test on a PC

    make            # needs SDL2 dev files; runs in a window (arrows, Enter, Esc, X, Y, S)
    make test       # headless: file-operation checks + screenshots in build/test/

`XPLORER_ROMS` / `XPLORER_GALLA` point the app at other folders, and `galla-xplorer <path>` opens a folder directly.

`xplorer/src/mustard-pixel.h` is copied from [GallaOS-Mustard](https://github.com/GallaOS/GallaOS-Mustard) (generated font): update it when the font changes.
