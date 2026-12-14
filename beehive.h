/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  Beehive (.hive) container support.

  A .hive file packs an MSU-1 game into one file: a stored (uncompressed) zip
  whose first entry is manifest.json, followed by the ROM, the MSU-1 data file
  and the audio tracks. The format is specified in SPEC.md of the Beehive
  project (https://github.com/moroboshi69/beehive).

  This file opens a hive, validates its manifest and maps MSU-1 requests
  ("data file", "track N") to zip entries. The MSU-1 emulation itself stays in
  msu1.c, which asks for the active hive when it looks for companion files.

  A hive is recognised by its contents, never by its extension.
 ***********************************************************************************/

#ifndef _BEEHIVE_H_
#define _BEEHIVE_H_

#include <stddef.h>
#include <stdint.h>

#include "zipfile.h"
#include "beehive_map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BEEHIVE_FORMAT_VERSION	1

enum beehive_codec
{
	BEEHIVE_CODEC_PCM,	/* audio: original MSU-1 .pcm, stored */
	BEEHIVE_CODEC_FLAC,
	BEEHIVE_CODEC_VORBIS,
	BEEHIVE_CODEC_RAW,	/* data: original .msu, stored */
	BEEHIVE_CODEC_ZSTD	/* data: zstd seekable format */
};

struct beehive_track
{
	uint16_t	number;
	uint8_t		codec;
	uint32_t	samples;	/* sample frames at 44.1 kHz */
	uint32_t	loop;		/* loop start, in sample frames */
	int		entry;		/* zip entry index */
	uint8_t		playable;	/* FALSE: damaged, or a codec not built in */
};

/* Readers for the MSU-1 data file and the playing track; private to
   beehive.c. */
struct beehive_data;
struct beehive_audio;

struct beehive
{
	char			 path[4096];
	struct zip_archive	 ar;
	uint8_t			 is_open;
	struct beehive_map	 map;		/* the whole file, when mapped */

	int			 rom_entry;

	uint8_t			 has_data;
	uint8_t			 data_codec;
	uint32_t		 data_size;
	int			 data_entry;
	struct beehive_data	*data;		/* open reader, or NULL */

	struct beehive_track	*tracks;	/* sorted by number */
	int			 track_count;
	struct beehive_audio	*audio;		/* decoder for compressed tracks, or NULL */

	char			 title[256];
};

enum beehive_open_result
{
	BEEHIVE_NOT_A_HIVE = 0,	/* not a zip, or first entry isn't a Beehive manifest */
	BEEHIVE_OK         = 1,
	BEEHIVE_BROKEN     = -1	/* a Beehive pack this build can't use; see err */
};

/* Opens and validates a hive. On BEEHIVE_BROKEN, err holds a one-line reason. */
int  beehive_open  (struct beehive *hv, const char *path, char *err, size_t err_size);
void beehive_close (struct beehive *hv);

/* Reads the ROM entry into a malloc'd buffer (caller frees). */
uint8_t *beehive_read_rom (struct beehive *hv, uint32_t *len);

/* Track lookup; NULL if the manifest doesn't list that number. */
const struct beehive_track *beehive_find_track (const struct beehive *hv, unsigned number);

/* Number of tracks the game will find missing: damaged, or in a codec this
   build lacks. */
int  beehive_unsupported_tracks (const struct beehive *hv);

/* Whether the pack has a data file and its reader is open. */
int  beehive_data_supported (const struct beehive *hv);

/* Reads len bytes of the (uncompressed) MSU-1 data file at offset, from
   either codec. Returns the bytes read: fewer only at the end of the file or
   if the pack is damaged there. Allocates nothing: every buffer is sized when
   the hive is opened. */
uint32_t beehive_data_read (struct beehive *hv, uint32_t offset, uint8_t *out, uint32_t len);

/* Compressed tracks (FLAC, Vorbis) are presented to MSU-1 as the .pcm file they were
   made from: an 8-byte "MSU1" + loop header, then 4 bytes per stereo frame,
   so a track's size is 8 + samples * 4 and every offset means what it means
   in the original. One track is open at a time.

   open returns FALSE if the track can't be decoded. read returns the bytes
   read (fewer only at the end). Neither allocates: the decoder runs in memory
   sized when the hive was opened. */
int      beehive_track_open  (struct beehive *hv, const struct beehive_track *t);
void     beehive_track_close (struct beehive *hv);
uint32_t beehive_track_read  (struct beehive *hv, uint32_t offset, uint8_t *out, uint32_t len);

/* Whether beehive_open maps the file (default TRUE). Off, compressed tracks
   and data frames are read through the zip reader into buffers sized at
   open; the frontend's option exists for platforms where mapping misbehaves,
   and lets the tests cover both paths. */
void     beehive_set_mapping (int enabled);

/* The hive MSU-1 reads companion files from, or NULL. Set by the libretro
   layer around content load/unload. */
void            beehive_set_active (struct beehive *hv);
struct beehive *beehive_active     (void);

#ifdef __cplusplus
}
#endif

#endif
