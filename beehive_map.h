/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  Read-only memory mapping of a .hive, where the platform has it.

  Decoders then read compressed tracks and data frames in place: no copy, and
  a track change doesn't wait on a multi-megabyte read. Where mapping is
  unavailable (consoles, a frontend VFS path the OS can't open, address space
  too small) beehive_map_open fails and the caller reads through the zip
  reader instead.
 ***********************************************************************************/

#ifndef _BEEHIVE_MAP_H_
#define _BEEHIVE_MAP_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct beehive_map
{
	const uint8_t	*base;		/* NULL when not mapped */
	size_t		 size;
};

int  beehive_map_open  (struct beehive_map *m, const char *path);
void beehive_map_close (struct beehive_map *m);

#ifdef __cplusplus
}
#endif

#endif
