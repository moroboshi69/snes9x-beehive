/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  dr_flac, configured for Beehive.

  Every file that includes dr_flac.h must see the same options, or the
  drflac struct differs between them; include this instead.
 ***********************************************************************************/

#ifndef _BEEHIVE_FLAC_H_
#define _BEEHIVE_FLAC_H_

#include "beehive_prefix.h"

#define DR_FLAC_NO_STDIO	/* tracks are read through the hive's zip reader */
#define DR_FLAC_NO_OGG		/* Ogg-encapsulated FLAC isn't allowed in a .hive */
#define DR_FLAC_NO_WCHAR

#include "deps/dr_libs/dr_flac.h"

#endif
