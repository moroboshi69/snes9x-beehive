/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  The zstd decompressor (deps/zstd), built as one translation unit.

  Beehive needs only decompression, for the MSU-1 data file of a .hive. The
  build switches zstd needs are set here rather than in every Makefile, so a
  build that lists this file needs nothing else.
 ***********************************************************************************/

#include "beehive_prefix.h"	/* before any vendored code */

#define ZSTD_DISABLE_ASM	1	/* portable C only: no x86-64 assembly */
#define ZSTD_LEGACY_SUPPORT	0	/* no pre-1.0 frame formats */

#include "deps/zstd/lib/common/debug.c"
#include "deps/zstd/lib/common/entropy_common.c"
/* FSE_isError and HUF_isError are now defined (prefixed). zstd redefines
   them, and ZSTD_isError, as inline macros further on; drop the prefix
   macros so that doesn't clash. */
#undef FSE_isError
#undef HUF_isError
#undef ZSTD_isError
#include "deps/zstd/lib/common/error_private.c"
#include "deps/zstd/lib/common/fse_decompress.c"
#include "deps/zstd/lib/common/xxhash.c"
#include "deps/zstd/lib/decompress/huf_decompress.c"
#include "deps/zstd/lib/decompress/zstd_ddict.c"
#include "deps/zstd/lib/decompress/zstd_decompress.c"
#include "deps/zstd/lib/decompress/zstd_decompress_block.c"

/* zstd_common.c is left out: it holds only public wrappers, and its
   #undef ZSTD_isError would drop the beehive_ prefix. The two that are
   used (by beehive.c and the decoder) are defined here. */
#undef ZSTD_isError
#ifndef BEEHIVE_NO_PREFIX
#define ZSTD_isError beehive_ZSTD_isError
#endif
unsigned ZSTD_isError (size_t code)
{
	return (ERR_isError(code));
}

ZSTD_ErrorCode ZSTD_getErrorCode (size_t code)
{
	return (ERR_getErrorCode(code));
}

