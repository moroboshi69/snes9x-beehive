# Vendored decoders for Beehive (.hive) support

Third-party code bundled so the core builds with no system packages (see AGENTS.md).
Files are copied unmodified. To update one, replace it from the source below and update
this table.

| Directory | Library | Version | Source | Licence |
|---|---|---|---|---|
| `stb_vorbis/` | stb_vorbis (Ogg Vorbis decoder) | v1.25, commit `21866938dc8288aec83f31bb02e655a0d3847cd7` | https://github.com/nothings/stb | public domain or MIT (see end of file) |
| `dr_libs/` | dr_flac (FLAC decoder) | v0.13.4 + two post-release fixes (seek division by zero, an undefined-behaviour fix), commit `dfbebc36e7a17a0f9511798c1bd77d96f0e74413` | https://github.com/mackron/dr_libs | public domain or MIT-0 (see end of file) |
| `zstd/` | Zstandard, **decompressor only** (`lib/common`, `lib/decompress`, `zstd.h`, `zstd_errors.h`) | 1.6.0 | https://github.com/facebook/zstd (copied from the checksum-verified `zstd-sys` 2.2.0 crate) | BSD (`zstd/LICENSE`) |

`pool.*` and `threading.*` were left out of zstd: they are only used by the compressor.

## Build notes

- zstd sources to compile: `lib/common/{debug,entropy_common,error_private,fse_decompress,xxhash,zstd_common}.c`
  and `lib/decompress/{huf_decompress,zstd_ddict,zstd_decompress,zstd_decompress_block}.c`,
  with `-DZSTD_DISABLE_ASM -DZSTD_LEGACY_SUPPORT=0`.
- stb_vorbis: build with `STB_VORBIS_NO_STDIO` and `STB_VORBIS_NO_PUSHDATA_API`. It decodes from
  memory, using a caller-supplied `stb_vorbis_alloc` arena.
- dr_flac: header-only; define `DR_FLAC_IMPLEMENTATION` and `DR_FLAC_NO_STDIO` in one source file.

## Symbol prefix

The decoders' global symbols are renamed with a `beehive_` prefix by
`beehive_prefix.h`, so a statically linked build cannot collide with the
frontend's own copies (RetroArch carries stb_vorbis, dr_flac and, on some
platforms, zstd). After updating anything here, regenerate it:

    sh tools/make_prefix_h.sh

`tests/check_symbols.sh` (run by `make -C tests check` and CI) fails if any
global symbol from the Beehive objects lacks the prefix. zstd's
`common/zstd_common.c` is not built: it holds only public wrappers, and its
`#undef ZSTD_isError` would drop the prefix; `beehive_zstd.c` defines the two
wrappers the core uses.
