/***********************************************************************************
  The zstd decompressor (deps/zstd), built as one translation unit.

  Beehive needs only decompression, for the MSU-1 data file of a .hive. The
  build switches zstd needs are set here rather than in every Makefile, so a
  build that lists this file needs nothing else.
 ***********************************************************************************/

#define ZSTD_DISABLE_ASM	1	/* portable C only: no x86-64 assembly */
#define ZSTD_LEGACY_SUPPORT	0	/* no pre-1.0 frame formats */

#include "deps/zstd/lib/common/debug.c"
#include "deps/zstd/lib/common/entropy_common.c"
#include "deps/zstd/lib/common/error_private.c"
#include "deps/zstd/lib/common/fse_decompress.c"
#include "deps/zstd/lib/common/xxhash.c"
#include "deps/zstd/lib/common/zstd_common.c"
#include "deps/zstd/lib/decompress/huf_decompress.c"
#include "deps/zstd/lib/decompress/zstd_ddict.c"
#include "deps/zstd/lib/decompress/zstd_decompress.c"
#include "deps/zstd/lib/decompress/zstd_decompress_block.c"
