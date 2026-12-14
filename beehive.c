/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  Beehive (.hive) container support. See beehive.h.
 ***********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "beehive.h"
#include "json_min.h"

#include "beehive_prefix.h"	/* before any vendored header */
#define ZSTD_STATIC_LINKING_ONLY	/* ZSTD_initStaticDCtx, ZSTD_estimateDCtxSize */
#include "deps/zstd/lib/zstd.h"
#include "beehive_flac.h"
#include "beehive_vorbis.h"

#define MANIFEST_NAME		"manifest.json"
#define MANIFEST_MAX		(4 * 1024 * 1024)
#define BEEHIVE_PATH_MAX	1024

/* zstd seekable format (SPEC.md section 5): independent zstd frames, then a
   skippable frame holding the seek table:

     [frame 0]...[frame N-1]
     [0x184D2A5E u32][table size u32]
         N x [compressed size u32][decompressed size u32]([checksum u32])
         [N u32][descriptor u8][0x8F92EAB1 u32]

   All little-endian. Descriptor bit 7 = entries carry a checksum. */
#define SEEKABLE_MAGIC		0x8F92EAB1UL
#define SKIPPABLE_MAGIC		0x184D2A5EUL
#define SEEKABLE_FOOTER		9
#define SEEKABLE_MAX_FRAMES	(1UL << 22)
#define SEEKABLE_MAX_FRAME	(16UL * 1024 * 1024)

struct beehive_data
{
	struct zip_file	 zf;		/* the data entry, on the hive's archive */
	uint8_t		 codec;

	/* zstd only. Frame i holds bytes [d_off[i], d_off[i + 1]) of the data
	   file and is stored at [c_off[i], c_off[i + 1]) of the entry. */
	uint32_t	 frames;
	uint32_t	*d_off;
	uint32_t	*c_off;
	const uint8_t	*src;		/* the entry in the mapped file, or NULL */
	uint8_t		*cbuf;		/* one compressed frame, when not mapped */
	uint8_t		*frame;		/* the decoded frame */
	long		 cached;	/* frame index held in `frame`, or -1 */
	void		*dctx_mem;
	ZSTD_DCtx	*dctx;
};

/* Decoder for the playing compressed track (FLAC or Vorbis).

   dr_flac allocates when a stream opens, and tracks open during play, so it
   gets a bump allocator over one block sized at hive open: every FLAC track
   is opened once then, with the allocator counting instead of serving, and
   the largest need wins. Frees are no-ops; each track open starts the block
   over. */
#define AUDIO_BLOCK	4096		/* frames decoded per refill */
#define ARENA_ALIGN	16

struct beehive_audio
{
	struct zip_file			 zf;		/* the track's entry */
	uint32_t			 pos;		/* stream position for dr_flac */
	uint32_t			 size;
	drflac				*flac;
	stb_vorbis			*vorb;
	uint8_t				 codec;
	const struct beehive_track	*track;
	uint8_t				 open;

	drflac_allocation_callbacks	 alloc;
	uint8_t				*arena;
	size_t				 arena_size;
	size_t				 arena_used;
	uint8_t				 measuring;	/* count, serve from malloc */
	size_t				 arena_peak;

	/* stb_vorbis decodes from memory: from the mapped file, or else the
	   whole compressed track is read into ogg when it opens. It decodes in
	   varena. */
	uint8_t				*ogg;
	uint32_t			 ogg_size;
	char				*varena;
	stb_vorbis_alloc		 valloc;
	size_t				 valloc_peak;

	/* Decoded frames [cache_start, cache_start + cache_count). dec_pos is
	   the decoder's next frame, so a sequential refill never seeks. */
	int16_t				 cache[AUDIO_BLOCK * 2];
	uint32_t			 cache_start;
	uint32_t			 cache_count;
	uint32_t			 dec_pos;
};

static struct beehive	*active_hive = NULL;

void beehive_set_active (struct beehive *hv)
{
	active_hive = (hv && hv->is_open) ? hv : NULL;
}

struct beehive *beehive_active (void)
{
	return (active_hive);
}

static int set_err (char *err, size_t err_size, const char *msg)
{
	if (err && err_size)
	{
		strncpy(err, msg, err_size - 1);
		err[err_size - 1] = '\0';
	}
	return (BEEHIVE_BROKEN);
}

static int parse_audio_codec (const char *s)
{
	if (!strcmp(s, "pcm"))    return (BEEHIVE_CODEC_PCM);
	if (!strcmp(s, "flac"))   return (BEEHIVE_CODEC_FLAC);
	if (!strcmp(s, "vorbis")) return (BEEHIVE_CODEC_VORBIS);
	return (-1);
}

static int parse_data_codec (const char *s)
{
	if (!strcmp(s, "raw"))           return (BEEHIVE_CODEC_RAW);
	if (!strcmp(s, "zstd-seekable")) return (BEEHIVE_CODEC_ZSTD);
	return (-1);
}

/* Entry paths are relative, '/'-separated and never climb out of the pack. */
static int path_ok (const char *p)
{
	return (p[0] && p[0] != '/' && !strchr(p, '\\') && !strstr(p, ".."));
}

static int find_entry (struct beehive *hv, const char *name)
{
	return (zip_find_name(&hv->ar, name, 0));
}

static int track_cmp (const void *a, const void *b)
{
	const struct beehive_track *ta = (const struct beehive_track *) a;
	const struct beehive_track *tb = (const struct beehive_track *) b;
	return ((int) ta->number - (int) tb->number);
}

/* One element of "tracks". */
static int parse_track (struct json_cur *c, struct beehive *hv, struct beehive_track *t,
                        char *err, size_t err_size)
{
	char		key[32];
	char		str[BEEHIVE_PATH_MAX];
	uint64_t	v;
	int		have_num = 0, have_path = 0, have_codec = 0, have_samples = 0;

	memset(t, 0, sizeof(*t));
	t->entry = -1;
	if (!beehive_json_object_begin(c))
		return (0);
	while (beehive_json_object_next(c, key, sizeof(key)))
	{
		if (!strcmp(key, "number"))
		{
			if (!beehive_json_read_uint(c, &v) || v > 0xFFFF)
				return (set_err(err, err_size, "track number out of range"), 0);
			t->number = (uint16_t) v;
			have_num = 1;
		}
		else if (!strcmp(key, "path"))
		{
			if (!beehive_json_read_string(c, str, sizeof(str)))
				return (0);
			if (!path_ok(str))
				return (set_err(err, err_size, "invalid track path"), 0);
			t->entry = find_entry(hv, str);
			if (t->entry < 0)
				return (set_err(err, err_size, "a track listed in the manifest is missing"), 0);
			have_path = 1;
		}
		else if (!strcmp(key, "codec"))
		{
			int codec;
			if (!beehive_json_read_string(c, str, sizeof(str)))
				return (0);
			codec = parse_audio_codec(str);
			if (codec < 0)
				return (set_err(err, err_size, "a track uses an unknown audio codec"), 0);
			t->codec = (uint8_t) codec;
			have_codec = 1;
		}
		else if (!strcmp(key, "samples"))
		{
			/* The MSU-1 layer addresses a track as a virtual .pcm file
			   (8-byte header + 4 bytes per frame) with 32-bit offsets. */
			if (!beehive_json_read_uint(c, &v) || v > (0xFFFFFFFFu - 8) / 4)
				return (set_err(err, err_size, "track too long"), 0);
			t->samples = (uint32_t) v;
			have_samples = 1;
		}
		else if (!strcmp(key, "loop"))
		{
			if (!beehive_json_read_uint(c, &v) || v > 0xFFFFFFFFu)
				return (set_err(err, err_size, "track loop point out of range"), 0);
			t->loop = (uint32_t) v;
		}
		else
			beehive_json_skip_value(c);
	}
	if (c->err)
		return (0);
	if (!have_num || !have_path || !have_codec || !have_samples)
		return (set_err(err, err_size, "a track is missing a required field"), 0);
	if (t->samples > 0 && t->loop >= t->samples)
		return (set_err(err, err_size, "a track's loop point is past its end"), 0);
	return (1);
}

static int parse_manifest (struct beehive *hv, const char *text, size_t len,
                           char *err, size_t err_size)
{
	struct json_cur	c;
	char		key[32];
	char		str[BEEHIVE_PATH_MAX];
	uint64_t	v;
	int		have_format = 0, have_version = 0, have_rom = 0, cap = 0, i;

	beehive_json_init(&c, text, len);
	if (!beehive_json_object_begin(&c))
		return (set_err(err, err_size, "manifest.json is not a JSON object"));

	while (beehive_json_object_next(&c, key, sizeof(key)))
	{
		if (!strcmp(key, "format"))
		{
			if (!beehive_json_read_string(&c, str, sizeof(str)))
				break;
			if (strcmp(str, "beehive"))
				return (BEEHIVE_NOT_A_HIVE);
			have_format = 1;
		}
		else if (!strcmp(key, "version"))
		{
			if (!beehive_json_read_uint(&c, &v))
				break;
			if (v != BEEHIVE_FORMAT_VERSION)
				return (set_err(err, err_size, "pack uses a newer Beehive format version; update the core"));
			have_version = 1;
		}
		else if (!strcmp(key, "title"))
		{
			if (!beehive_json_read_string(&c, hv->title, sizeof(hv->title)))
				break;
		}
		else if (!strcmp(key, "rom"))
		{
			if (!beehive_json_object_begin(&c))
				break;
			while (beehive_json_object_next(&c, key, sizeof(key)))
			{
				if (!strcmp(key, "path"))
				{
					if (!beehive_json_read_string(&c, str, sizeof(str)))
						break;
					if (!path_ok(str))
						return (set_err(err, err_size, "invalid ROM path"));
					hv->rom_entry = find_entry(hv, str);
					if (hv->rom_entry < 0)
						return (set_err(err, err_size, "the ROM listed in the manifest is missing"));
					have_rom = 1;
				}
				else
					beehive_json_skip_value(&c);
			}
		}
		else if (!strcmp(key, "data"))
		{
			int have_path = 0, have_codec = 0, have_size = 0;

			if (!beehive_json_object_begin(&c))
				break;
			while (beehive_json_object_next(&c, key, sizeof(key)))
			{
				if (!strcmp(key, "path"))
				{
					if (!beehive_json_read_string(&c, str, sizeof(str)))
						break;
					if (!path_ok(str))
						return (set_err(err, err_size, "invalid data file path"));
					hv->data_entry = find_entry(hv, str);
					if (hv->data_entry < 0)
						return (set_err(err, err_size, "the data file listed in the manifest is missing"));
					have_path = 1;
				}
				else if (!strcmp(key, "codec"))
				{
					int codec;
					if (!beehive_json_read_string(&c, str, sizeof(str)))
						break;
					codec = parse_data_codec(str);
					if (codec < 0)
						return (set_err(err, err_size, "the data file uses an unknown codec"));
					hv->data_codec = (uint8_t) codec;
					have_codec = 1;
				}
				else if (!strcmp(key, "size"))
				{
					/* MSU-1 data offsets are 32-bit. */
					if (!beehive_json_read_uint(&c, &v) || v > 0xFFFFFFFFu)
						return (set_err(err, err_size, "data file too large for MSU-1"));
					hv->data_size = (uint32_t) v;
					have_size = 1;
				}
				else
					beehive_json_skip_value(&c);
			}
			if (c.err)
				break;
			if (!have_path || !have_codec || !have_size)
				return (set_err(err, err_size, "the data entry is missing a required field"));
			hv->has_data = 1;
		}
		else if (!strcmp(key, "tracks"))
		{
			if (!beehive_json_array_begin(&c))
				break;
			while (beehive_json_array_next(&c))
			{
				if (hv->track_count == cap)
				{
					int			 ncap = cap ? cap * 2 : 32;
					struct beehive_track	*nt;

					if (ncap > 65536)
						return (set_err(err, err_size, "too many tracks"));
					nt = (struct beehive_track *) realloc(hv->tracks, ncap * sizeof(*nt));
					if (!nt)
						return (set_err(err, err_size, "out of memory"));
					hv->tracks = nt;
					cap = ncap;
				}
				if (!parse_track(&c, hv, &hv->tracks[hv->track_count], err, err_size))
					return (c.err ? set_err(err, err_size, "manifest.json is malformed") : BEEHIVE_BROKEN);
				hv->track_count++;
			}
		}
		else
			beehive_json_skip_value(&c);
	}

	if (c.err || !beehive_json_at_end(&c))
		return (set_err(err, err_size, "manifest.json is malformed"));
	if (!have_format)
		return (BEEHIVE_NOT_A_HIVE);
	if (!have_version)
		return (set_err(err, err_size, "manifest.json has no version"));
	if (!have_rom)
		return (set_err(err, err_size, "manifest.json names no ROM"));

	if (hv->track_count > 1)
		qsort(hv->tracks, hv->track_count, sizeof(*hv->tracks), track_cmp);
	for (i = 1; i < hv->track_count; i++)
		if (hv->tracks[i].number == hv->tracks[i - 1].number)
			return (set_err(err, err_size, "a track number is listed twice"));

	return (BEEHIVE_OK);
}

static uint32_t rd_le32 (const uint8_t *p)
{
	return ((uint32_t) p[0] | ((uint32_t) p[1] << 8) |
	        ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24));
}

static int mapping_enabled = 1;

void beehive_set_mapping (int enabled)
{
	mapping_enabled = enabled;
}

/* A stored entry's bytes in the mapped file, or NULL (not mapped, not
   stored, or not inside the file). */
static const uint8_t *entry_bytes (const struct beehive *hv, int entry)
{
	const struct zip_entry	*e;

	if (!hv->map.base || entry < 0 || entry >= hv->ar.count)
		return (NULL);
	e = &hv->ar.entries[entry];
	if (e->method != ZIP_METHOD_STORE || e->comp_size != e->uncomp_size ||
	    e->data_off > hv->map.size || e->comp_size > hv->map.size - e->data_off)
		return (NULL);
	return (hv->map.base + e->data_off);
}

static void data_free (struct beehive_data *d)
{
	if (!d)
		return;
	zip_file_close(&d->zf);
	free(d->d_off);
	free(d->c_off);
	free(d->cbuf);
	free(d->frame);
	free(d->dctx_mem);
	free(d);
}

/* Reads and checks the seek table, then sizes every buffer a read can need. */
static int data_open_zstd (struct beehive *hv, struct beehive_data *d,
                           char *err, size_t err_size)
{
	uint32_t	entry_size = zip_file_size(&d->zf);
	uint8_t		foot[SEEKABLE_FOOTER];
	uint8_t		head[8];
	uint8_t		*table;
	uint32_t	n, entry_len, table_len, table_start, i;
	uint32_t	max_c = 0, max_d = 0;
	uint64_t	c_sum = 0, d_sum = 0;
	size_t		ws;

	if (d->zf.entry.method != ZIP_METHOD_STORE)
		return (set_err(err, err_size, "the data file must be stored, not zip-compressed"), 0);
	if (entry_size < SEEKABLE_FOOTER + 8 ||
	    zip_file_read(&d->zf, entry_size - SEEKABLE_FOOTER, foot, SEEKABLE_FOOTER) != SEEKABLE_FOOTER ||
	    rd_le32(foot + 5) != SEEKABLE_MAGIC)
		return (set_err(err, err_size, "the data file has no zstd seek table"), 0);
	if (foot[4] & 0x7C)	/* reserved descriptor bits */
		return (set_err(err, err_size, "the data file's seek table is corrupt"), 0);

	n         = rd_le32(foot);
	entry_len = (foot[4] & 0x80) ? 12 : 8;
	if (n > SEEKABLE_MAX_FRAMES)
		return (set_err(err, err_size, "the data file's seek table is corrupt"), 0);
	table_len = n * entry_len + SEEKABLE_FOOTER;
	if ((uint64_t) table_len + 8 > entry_size)
		return (set_err(err, err_size, "the data file's seek table is corrupt"), 0);
	table_start = entry_size - table_len - 8;

	if (zip_file_read(&d->zf, table_start, head, 8) != 8 ||
	    rd_le32(head) != SKIPPABLE_MAGIC || rd_le32(head + 4) != table_len)
		return (set_err(err, err_size, "the data file's seek table is corrupt"), 0);

	table    = (uint8_t *) malloc(table_len);
	d->d_off = (uint32_t *) malloc((n + 1) * sizeof(uint32_t));
	d->c_off = (uint32_t *) malloc((n + 1) * sizeof(uint32_t));
	if (!table || !d->d_off || !d->c_off)
	{
		free(table);
		return (set_err(err, err_size, "out of memory"), 0);
	}
	if (zip_file_read(&d->zf, table_start + 8, table, table_len) != table_len)
	{
		free(table);
		return (set_err(err, err_size, "can't read the data file's seek table"), 0);
	}

	for (i = 0; i < n; i++)
	{
		uint32_t c = rd_le32(table + i * entry_len);
		uint32_t u = rd_le32(table + i * entry_len + 4);

		d->c_off[i] = (uint32_t) c_sum;
		d->d_off[i] = (uint32_t) d_sum;
		c_sum += c;
		d_sum += u;
		if (c == 0 || u == 0 || u > SEEKABLE_MAX_FRAME ||
		    (size_t) c > ZSTD_COMPRESSBOUND((size_t) u) || c_sum > table_start || d_sum > 0xFFFFFFFFUL)
		{
			free(table);
			return (set_err(err, err_size, "the data file's seek table is corrupt"), 0);
		}
		if (c > max_c) max_c = c;
		if (u > max_d) max_d = u;
	}
	free(table);
	d->c_off[n] = (uint32_t) c_sum;
	d->d_off[n] = (uint32_t) d_sum;
	d->frames   = n;

	if (c_sum != table_start)
		return (set_err(err, err_size, "the data file's seek table doesn't match its frames"), 0);
	if (d_sum != hv->data_size)
		return (set_err(err, err_size, "the data file's size doesn't match the manifest"), 0);

	ws          = ZSTD_estimateDCtxSize();
	d->dctx_mem = malloc(ws);
	d->src      = entry_bytes(hv, hv->data_entry);
	d->cbuf     = d->src ? NULL : (uint8_t *) malloc(max_c ? max_c : 1);
	d->frame    = (uint8_t *) malloc(max_d ? max_d : 1);
	if (!d->dctx_mem || (!d->src && !d->cbuf) || !d->frame)
		return (set_err(err, err_size, "out of memory"), 0);
	/* A static context lives in the workspace given here and never
	   allocates afterwards. */
	d->dctx = ZSTD_initStaticDCtx(d->dctx_mem, ws);
	if (!d->dctx)
		return (set_err(err, err_size, "can't set up the zstd decoder"), 0);
	d->cached = -1;
	return (1);
}

static int data_open (struct beehive *hv, char *err, size_t err_size)
{
	struct beehive_data	*d = (struct beehive_data *) calloc(1, sizeof(*d));

	if (!d)
		return (set_err(err, err_size, "out of memory"), 0);
	d->cached = -1;
	d->codec  = hv->data_codec;
	if (!zip_file_open(&d->zf, &hv->ar, hv->data_entry))
	{
		free(d);
		return (set_err(err, err_size, "can't open the data file"), 0);
	}

	if (d->codec == BEEHIVE_CODEC_RAW)
	{
		if (zip_file_size(&d->zf) != hv->data_size)
		{
			data_free(d);
			return (set_err(err, err_size, "the data file's size doesn't match the manifest"), 0);
		}
	}
	else if (!data_open_zstd(hv, d, err, err_size))
	{
		data_free(d);
		return (0);
	}

	hv->data = d;
	return (1);
}

/* Decodes frame i into d->frame unless it is already there. */
static int data_load_frame (struct beehive_data *d, uint32_t i)
{
	uint32_t	 c_len = d->c_off[i + 1] - d->c_off[i];
	uint32_t	 d_len = d->d_off[i + 1] - d->d_off[i];
	const uint8_t	*c;
	size_t		 got;

	if (d->cached == (long) i)
		return (1);
	d->cached = -1;
	if (d->src)
		c = d->src + d->c_off[i];	/* in place: seek table sums checked at open */
	else
	{
		if (zip_file_read(&d->zf, d->c_off[i], d->cbuf, c_len) != c_len)
			return (0);
		c = d->cbuf;
	}
	got = ZSTD_decompressDCtx(d->dctx, d->frame, d_len, c, c_len);
	if (ZSTD_isError(got) || got != d_len)
		return (0);
	d->cached = (long) i;
	return (1);
}

uint32_t beehive_data_read (struct beehive *hv, uint32_t offset, uint8_t *out, uint32_t len)
{
	struct beehive_data	*d = hv ? hv->data : NULL;
	uint32_t		 done = 0;

	if (!d)
		return (0);
	if (d->codec == BEEHIVE_CODEC_RAW)
		return (zip_file_read(&d->zf, offset, out, len));

	while (done < len)
	{
		uint32_t	pos = offset + done;
		uint32_t	i, n;

		if (pos < offset || pos >= d->d_off[d->frames])	/* wrapped, or past the end */
			break;

		/* MSU-1 reads the data port a byte at a time and mostly
		   sequentially, so the cached frame nearly always holds pos. */
		if (d->cached >= 0 && pos >= d->d_off[d->cached] && pos < d->d_off[d->cached + 1])
			i = (uint32_t) d->cached;
		else
		{
			uint32_t lo = 0, hi = d->frames;	/* d_off[lo] <= pos < d_off[hi] */

			while (hi - lo > 1)
			{
				uint32_t mid = lo + (hi - lo) / 2;
				if (d->d_off[mid] <= pos)
					lo = mid;
				else
					hi = mid;
			}
			i = lo;
		}

		if (!data_load_frame(d, i))
			break;
		n = d->d_off[i + 1] - pos;
		if (n > len - done)
			n = len - done;
		memcpy(out + done, d->frame + (pos - d->d_off[i]), n);
		done += n;
	}
	return (done);
}

/* ---- compressed tracks ---------------------------------------------------- */

static int codec_supported (int codec)
{
	return (codec == BEEHIVE_CODEC_PCM || codec == BEEHIVE_CODEC_FLAC ||
	        codec == BEEHIVE_CODEC_VORBIS ||
	        codec == BEEHIVE_CODEC_RAW || codec == BEEHIVE_CODEC_ZSTD);
}


static size_t arena_round (size_t sz)
{
	return ((sz + ARENA_ALIGN - 1) & ~(size_t) (ARENA_ALIGN - 1));
}

/* Each block carries its size in an ARENA_ALIGN-byte header, for realloc. */
static void *arena_malloc (size_t sz, void *ud)
{
	struct beehive_audio	*a    = (struct beehive_audio *) ud;
	size_t			 need = ARENA_ALIGN + arena_round(sz);
	uint8_t			*p;

	if (a->measuring)
	{
		p = (uint8_t *) malloc(need);
		if (!p)
			return (NULL);
		a->arena_used += need;
		if (a->arena_used > a->arena_peak)
			a->arena_peak = a->arena_used;
	}
	else
	{
		if (need > a->arena_size - a->arena_used)
			return (NULL);
		p = a->arena + a->arena_used;
		a->arena_used += need;
	}
	memcpy(p, &sz, sizeof(sz));
	return (p + ARENA_ALIGN);
}

static void arena_free (void *ptr, void *ud)
{
	struct beehive_audio	*a = (struct beehive_audio *) ud;

	if (ptr && a->measuring)
		free((uint8_t *) ptr - ARENA_ALIGN);
}

static void *arena_realloc (void *ptr, size_t sz, void *ud)
{
	void	*np;
	size_t	 old;

	if (!ptr)
		return (arena_malloc(sz, ud));
	np = arena_malloc(sz, ud);
	if (!np)
		return (NULL);
	memcpy(&old, (uint8_t *) ptr - ARENA_ALIGN, sizeof(old));
	memcpy(np, ptr, old < sz ? old : sz);
	arena_free(ptr, ud);
	return (np);
}

static size_t flac_on_read (void *ud, void *out, size_t n)
{
	struct beehive_audio	*a = (struct beehive_audio *) ud;
	uint32_t		 got;

	if (n > a->size - a->pos)
		n = a->size - a->pos;
	got = zip_file_read(&a->zf, a->pos, (uint8_t *) out, (uint32_t) n);
	a->pos += got;
	return (got);
}

static drflac_bool32 flac_on_seek (void *ud, int offset, drflac_seek_origin origin)
{
	struct beehive_audio	*a = (struct beehive_audio *) ud;
	int64_t			 base, to;

	switch (origin)
	{
		case DRFLAC_SEEK_SET: base = 0;       break;
		case DRFLAC_SEEK_CUR: base = a->pos;  break;
		case DRFLAC_SEEK_END: base = a->size; break;
		default:              return (DRFLAC_FALSE);
	}
	to = base + offset;
	if (to < 0 || to > (int64_t) a->size)
		return (DRFLAC_FALSE);
	a->pos = (uint32_t) to;
	return (DRFLAC_TRUE);
}

static drflac_bool32 flac_on_tell (void *ud, drflac_int64 *cursor)
{
	*cursor = ((struct beehive_audio *) ud)->pos;
	return (DRFLAC_TRUE);
}

/* Opens the track's stream: FLAC in its arena (or counting, when measuring),
   Vorbis from the track's bytes read into a.ogg, in its own arena (or with
   malloc, when measuring). */
static int audio_start (struct beehive *hv, struct beehive_audio *a, const struct beehive_track *t)
{
	if (!zip_file_open(&a->zf, &hv->ar, t->entry))
		return (0);
	a->pos   = 0;
	a->size  = zip_file_size(&a->zf);
	a->codec = t->codec;

	if (t->codec == BEEHIVE_CODEC_VORBIS)
	{
		const uint8_t	*bytes = entry_bytes(hv, t->entry);
		int		 err;

		if (!bytes)
		{
			if (a->size > a->ogg_size ||
			    zip_file_read(&a->zf, 0, a->ogg, a->size) != a->size)
			{
				zip_file_close(&a->zf);
				return (0);
			}
			bytes = a->ogg;
		}
		zip_file_close(&a->zf);
		if (a->size > 0x7FFFFFFF)
			return (0);
		a->vorb = stb_vorbis_open_memory(bytes, (int) a->size, &err,
		                                 a->measuring ? NULL : &a->valloc);
		return (a->vorb != NULL);
	}

	a->arena_used = 0;
	a->flac       = drflac_open(flac_on_read, flac_on_seek, flac_on_tell, a, &a->alloc);
	if (!a->flac)
	{
		zip_file_close(&a->zf);
		return (0);
	}
	return (1);
}

static void audio_stop (struct beehive_audio *a)
{
	if (a->flac)
	{
		drflac_close(a->flac);
		zip_file_close(&a->zf);
	}
	if (a->vorb)
		stb_vorbis_close(a->vorb);
	a->flac = NULL;
	a->vorb = NULL;
}

static int audio_seek (struct beehive_audio *a, uint32_t frame)
{
	if (a->vorb)
		return (stb_vorbis_seek(a->vorb, frame) != 0);
	return (drflac_seek_to_pcm_frame(a->flac, frame) != 0);
}

static uint32_t audio_decode (struct beehive_audio *a, int16_t *out, uint32_t frames)
{
	if (a->vorb)
	{
		int got = stb_vorbis_get_samples_short_interleaved(a->vorb, 2, out, (int) frames * 2);
		return (got > 0 ? (uint32_t) got : 0);
	}
	return ((uint32_t) drflac_read_pcm_frames_s16(a->flac, frames, out));
}

/* Opens the measuring pass's track and checks it is what MSU-1 plays:
   44.1 kHz stereo 16-bit, seekable to its last frame. Seeking may allocate,
   so it is part of the measurement. */
static int audio_probe (struct beehive *hv, struct beehive_audio *a, const struct beehive_track *t)
{
	int ok;

	if (!audio_start(hv, a, t))
		return (0);
	if (a->vorb)
	{
		stb_vorbis_info vi = stb_vorbis_get_info(a->vorb);
		size_t          need;

		ok   = vi.channels == 2 && vi.sample_rate == 44100;
		need = (size_t) vi.setup_memory_required +
		       (vi.temp_memory_required > vi.setup_temp_memory_required ?
		        vi.temp_memory_required : vi.setup_temp_memory_required);
		if (need > a->valloc_peak)
			a->valloc_peak = need;
	}
	else
		ok = a->flac->channels == 2 && a->flac->sampleRate == 44100 &&
		     a->flac->bitsPerSample == 16;
	if (ok && t->samples > 0)
		ok = audio_seek(a, t->samples - 1) && audio_seek(a, 0);
	audio_stop(a);
	return (ok);
}

static int is_compressed (const struct beehive_track *t)
{
	return (t->codec == BEEHIVE_CODEC_FLAC || t->codec == BEEHIVE_CODEC_VORBIS);
}

/* Checks every compressed track and sizes the decoders' memory: one arena
   for dr_flac, one buffer for the largest Vorbis track's bytes, one arena
   for stb_vorbis. A track that fails is marked unplayable, so the game sees
   it as missing; only running out of memory fails the hive. */
static int audio_setup (struct beehive *hv, char *err, size_t err_size)
{
	struct beehive_audio	*a;
	int			 i, any = 0, tries;
	uint32_t		 ogg_max = 0;

	for (i = 0; i < hv->track_count; i++)
	{
		struct beehive_track	*t = &hv->tracks[i];
		struct zip_file		 zf;

		t->playable = codec_supported(t->codec);
		if (!is_compressed(t))
			continue;
		any = 1;
		/* The bytes buffer is only for tracks not read in place. */
		if (t->codec == BEEHIVE_CODEC_VORBIS && !entry_bytes(hv, t->entry) &&
		    zip_file_open(&zf, &hv->ar, t->entry))
		{
			if (zip_file_size(&zf) > ogg_max)
				ogg_max = zip_file_size(&zf);
			zip_file_close(&zf);
		}
	}
	if (!any)
		return (1);

	a = (struct beehive_audio *) calloc(1, sizeof(*a));
	if (!a)
		return (set_err(err, err_size, "out of memory"), 0);
	hv->audio          = a;
	a->alloc.pUserData = a;
	a->alloc.onMalloc  = arena_malloc;
	a->alloc.onRealloc = arena_realloc;
	a->alloc.onFree    = arena_free;
	a->measuring       = 1;
	if (ogg_max)
	{
		a->ogg      = (uint8_t *) malloc(ogg_max);
		a->ogg_size = ogg_max;
		if (!a->ogg)
			return (set_err(err, err_size, "out of memory"), 0);
	}

	for (i = 0; i < hv->track_count; i++)
		if (is_compressed(&hv->tracks[i]) && !audio_probe(hv, a, &hv->tracks[i]))
			hv->tracks[i].playable = 0;
	a->measuring = 0;

	if (a->arena_peak)
	{
		a->arena_size = a->arena_peak + 4 * ARENA_ALIGN;
		a->arena      = (uint8_t *) malloc(a->arena_size);
		if (!a->arena)
			return (set_err(err, err_size, "out of memory"), 0);
	}

	/* stb_vorbis can only say what it needed after succeeding, so open
	   every Vorbis track in its arena now, growing it if one doesn't fit:
	   during play it must. */
	if (a->valloc_peak)
	{
		size_t size = a->valloc_peak + 1024;

		for (tries = 0; tries < 8; tries++)
		{
			int fits = 1;

			free(a->varena);
			a->varena = (char *) malloc(size);
			if (!a->varena)
				return (set_err(err, err_size, "out of memory"), 0);
			a->valloc.alloc_buffer                 = a->varena;
			a->valloc.alloc_buffer_length_in_bytes = (int) size;
			for (i = 0; i < hv->track_count && fits; i++)
			{
				const struct beehive_track *t = &hv->tracks[i];

				if (t->codec != BEEHIVE_CODEC_VORBIS || !t->playable)
					continue;
				fits = audio_start(hv, a, t) && audio_seek(a, t->samples ? t->samples - 1 : 0);
				audio_stop(a);
			}
			if (fits)
				break;
			size += size / 2;
		}
		if (tries == 8)
			return (set_err(err, err_size, "Vorbis tracks need too much memory"), 0);
	}
	return (1);
}

static void audio_free (struct beehive_audio *a)
{
	if (!a)
		return;
	if (a->open)
		audio_stop(a);
	free(a->arena);
	free(a->varena);
	free(a->ogg);
	free(a);
}

int beehive_track_open (struct beehive *hv, const struct beehive_track *t)
{
	struct beehive_audio	*a = hv ? hv->audio : NULL;

	if (!a || !t || !is_compressed(t) || !t->playable)
		return (0);
	beehive_track_close(hv);
	if (!audio_start(hv, a, t))
		return (0);
	a->track       = t;
	a->cache_start = 0;
	a->cache_count = 0;
	a->dec_pos     = 0;
	a->open        = 1;
	return (1);
}

void beehive_track_close (struct beehive *hv)
{
	struct beehive_audio	*a = hv ? hv->audio : NULL;

	if (!a || !a->open)
		return;
	audio_stop(a);
	a->open  = 0;
	a->track = NULL;
}

/* Fills the cache with AUDIO_BLOCK frames (fewer at the end) from frame. A
   decoder that comes up short is padded with silence so the track keeps the
   length the manifest gives it. */
static void audio_fill (struct beehive_audio *a, uint32_t frame)
{
	uint32_t	want = a->track->samples - frame;
	uint32_t	got  = 0;

	if (want > AUDIO_BLOCK)
		want = AUDIO_BLOCK;
	if (frame == a->dec_pos || audio_seek(a, frame))
		got = audio_decode(a, a->cache, want);
	if (got < want)
		memset(a->cache + got * 2, 0, (size_t) (want - got) * 4);
	a->cache_start = frame;
	a->cache_count = want;
	a->dec_pos     = (got == want) ? frame + want : 0xFFFFFFFFu;
}

uint32_t beehive_track_read (struct beehive *hv, uint32_t offset, uint8_t *out, uint32_t len)
{
	struct beehive_audio		*a = hv ? hv->audio : NULL;
	const struct beehive_track	*t;
	uint64_t			 size;
	uint32_t			 done = 0;

	if (!a || !a->open)
		return (0);
	t    = a->track;
	size = 8 + (uint64_t) t->samples * 4;
	if (offset >= size)
		return (0);
	if (len > size - offset)
		len = (uint32_t) (size - offset);

	/* The header the original .pcm had. */
	while (done < len && offset + done < 8)
	{
		uint32_t pos = offset + done;
		out[done++] = (uint8_t) (pos < 4 ? "MSU1"[pos] : (t->loop >> ((pos - 4) * 8)) & 0xFF);
	}

	while (done < len)
	{
		uint32_t	rel   = offset + done - 8;
		uint32_t	frame = rel / 4;
		uint32_t	byte  = rel % 4;
		uint32_t	i;

		if (frame < a->cache_start || frame >= a->cache_start + a->cache_count)
			audio_fill(a, frame);

		/* Little-endian bytes, as in the .pcm, whatever the host. */
		for (i = frame - a->cache_start; i < a->cache_count && done < len; i++)
		{
			for (; byte < 4 && done < len; byte++)
			{
				int16_t v = a->cache[i * 2 + (byte >> 1)];
				out[done++] = (uint8_t) ((byte & 1) ? ((uint16_t) v >> 8) : ((uint16_t) v & 0xFF));
			}
			byte = 0;
		}
	}
	return (done);
}

int beehive_open (struct beehive *hv, const char *path, char *err, size_t err_size)
{
	uint8_t		*manifest;
	uint32_t	 len;
	int		 result;

	memset(hv, 0, sizeof(*hv));
	hv->rom_entry  = -1;
	hv->data_entry = -1;
	if (err && err_size)
		err[0] = '\0';

	if (!path || strlen(path) >= sizeof(hv->path))
		return (BEEHIVE_NOT_A_HIVE);
	if (!zip_archive_open(&hv->ar, path))
		return (BEEHIVE_NOT_A_HIVE);

	/* The manifest must be the first entry: that is what makes a zip a hive. */
	if (hv->ar.count < 1 || strcmp(hv->ar.entries[0].name, MANIFEST_NAME) != 0 ||
	    hv->ar.entries[0].uncomp_size > MANIFEST_MAX)
	{
		zip_archive_close(&hv->ar);
		return (BEEHIVE_NOT_A_HIVE);
	}

	manifest = zip_read_entry(&hv->ar, 0, &len);
	if (!manifest)
	{
		zip_archive_close(&hv->ar);
		return (BEEHIVE_NOT_A_HIVE);
	}

	strcpy(hv->path, path);
	if (mapping_enabled)
		beehive_map_open(&hv->map, path);	/* failing is fine: zip reads */
	hv->is_open = 1;
	result = parse_manifest(hv, (const char *) manifest, len, err, err_size);
	free(manifest);

	/* The data file's reader and all its buffers are set up now, at load,
	   so reading it during play never allocates. */
	if (result == BEEHIVE_OK && hv->has_data && !data_open(hv, err, err_size))
		result = BEEHIVE_BROKEN;
	/* Likewise the track decoders, after every compressed track has been
	   checked. */
	if (result == BEEHIVE_OK && !audio_setup(hv, err, err_size))
		result = BEEHIVE_BROKEN;

	if (result != BEEHIVE_OK)
		beehive_close(hv);
	return (result);
}

void beehive_close (struct beehive *hv)
{
	if (active_hive == hv)
		active_hive = NULL;
	data_free(hv->data);
	audio_free(hv->audio);
	if (hv->is_open)
		zip_archive_close(&hv->ar);
	beehive_map_close(&hv->map);
	free(hv->tracks);
	memset(hv, 0, sizeof(*hv));
	hv->rom_entry  = -1;
	hv->data_entry = -1;
}

uint8_t *beehive_read_rom (struct beehive *hv, uint32_t *len)
{
	if (!hv->is_open || hv->rom_entry < 0)
		return (NULL);
	return (zip_read_entry(&hv->ar, hv->rom_entry, len));
}

const struct beehive_track *beehive_find_track (const struct beehive *hv, unsigned number)
{
	int	lo = 0, hi = hv->track_count - 1;

	while (lo <= hi)
	{
		int mid = (lo + hi) / 2;

		if (hv->tracks[mid].number == number)
			return (&hv->tracks[mid]);
		if (hv->tracks[mid].number < number)
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	return (NULL);
}

int beehive_unsupported_tracks (const struct beehive *hv)
{
	int	i, n = 0;

	for (i = 0; i < hv->track_count; i++)
		if (!hv->tracks[i].playable)
			n++;
	return (n);
}

int beehive_data_supported (const struct beehive *hv)
{
	return (hv->has_data && hv->data != NULL);
}
