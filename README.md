# Snes9x Beehive

This fork of the Snes9x libretro core also plays **Beehive packs** (`.hive`) of MSU-1
games, made with the [Beehive packager](https://github.com/moroboshi69/beehive) (format: its
`SPEC.md`). A pack holds the ROM, the MSU-1 data file (compressed with seekable zstd) and
every audio track (FLAC or Ogg Vorbis) in one file. Everything else is stock Snes9x.

- Load a `.hive` like any other game. The core is named "Snes9x Beehive"
  (`snes9x_beehive_libretro`), so it installs alongside the stock core.
- Tests: `make -C tests check` (see `tests/beehive_test.c`).

Where the code is: `beehive.c` reads the pack and maps MSU-1 requests to its entries;
`msu1.c` asks it for the data file and tracks; `beehive_flac.c`, `beehive_vorbis.c` and
`beehive_zstd.c` wrap the vendored decoders.

The Beehive support is by Sean B. Moore (2026) and, like the rest of the core, is under the
Snes9x licence (`LICENSE`): free, but not for commercial use.

----

# Snes9x
*Snes9x - Portable Super Nintendo Entertainment System (TM) emulator*

This is the official source code repository for the Snes9x project.

Please check the [Wiki](https://github.com/snes9xgit/snes9x/wiki) for additional information.
