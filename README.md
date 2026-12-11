# GallaOS Apps

Apps for [GallaOS](https://github.com/GallaOS/GallaOS), each in its own folder, in GallaUI's style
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
- Settings (hidden files, sort) are kept in `ROMS:/galla/xplorer.cfg`.

### Install into the image

From the GallaOS repo: `git apply integration/GallaOS-add-xplorer.patch` (adds the Buildroot package, enables it
in `galla_defconfig`, and makes `S30galla-roms` copy `Galla Xplorer.sh` into `ROMS:/galla/apps`). Then rebuild.

### Install on a running device (no rebuild)

Build for aarch64 against the image's SDL2, then copy to the ROMS partition:

    ROMS:/galla/apps/Galla Xplorer.sh               (from xplorer/galla-xplorer.sh)
    ROMS:/galla/apps/galla-xplorer/galla-xplorer    (the binary)

### Build / test on a PC

    make            # needs SDL2 dev files; runs in a window (arrows, Enter, Esc, X, Y, S)
    make test       # headless: file-operation checks + screenshots in build/test/

`XPLORER_ROMS` / `XPLORER_GALLA` point the app at other folders, and `galla-xplorer <path>` opens a folder directly.

`xplorer/src/galla-pixel.h` is copied from GallaOS-Frontend (generated font): update it when the font changes.
