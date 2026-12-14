/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  stb_vorbis, configured for Beehive.

  Include this rather than stb_vorbis.c so every file sees the same options.
 ***********************************************************************************/

#ifndef _BEEHIVE_VORBIS_H_
#define _BEEHIVE_VORBIS_H_

#include "beehive_prefix.h"

#define STB_VORBIS_NO_STDIO		/* tracks are decoded from memory */
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_MAX_CHANNELS	2	/* MSU-1 audio is stereo */

#ifndef STB_VORBIS_IMPLEMENTATION
#define STB_VORBIS_HEADER_ONLY
#endif
#include "deps/stb_vorbis/stb_vorbis.c"

#endif
