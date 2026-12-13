/***********************************************************************************
  Beehive (.hive) container support. See beehive.h.
 ***********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "beehive.h"
#include "json_min.h"

#define ZSTD_STATIC_LINKING_ONLY	/* ZSTD_initStaticDCtx, ZSTD_estimateDCtxSize */
#include "deps/zstd/lib/zstd.h"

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
	uint8_t		*cbuf;		/* one compressed frame */
	uint8_t		*frame;		/* the decoded frame */
	long		 cached;	/* frame index held in `frame`, or -1 */
	void		*dctx_mem;
	ZSTD_DCtx	*dctx;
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
	if (!json_object_begin(c))
		return (0);
	while (json_object_next(c, key, sizeof(key)))
	{
		if (!strcmp(key, "number"))
		{
			if (!json_read_uint(c, &v) || v > 0xFFFF)
				return (set_err(err, err_size, "track number out of range"), 0);
			t->number = (uint16_t) v;
			have_num = 1;
		}
		else if (!strcmp(key, "path"))
		{
			if (!json_read_string(c, str, sizeof(str)))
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
			if (!json_read_string(c, str, sizeof(str)))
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
			if (!json_read_uint(c, &v) || v > (0xFFFFFFFFu - 8) / 4)
				return (set_err(err, err_size, "track too long"), 0);
			t->samples = (uint32_t) v;
			have_samples = 1;
		}
		else if (!strcmp(key, "loop"))
		{
			if (!json_read_uint(c, &v) || v > 0xFFFFFFFFu)
				return (set_err(err, err_size, "track loop point out of range"), 0);
			t->loop = (uint32_t) v;
		}
		else
			json_skip_value(c);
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

	json_init(&c, text, len);
	if (!json_object_begin(&c))
		return (set_err(err, err_size, "manifest.json is not a JSON object"));

	while (json_object_next(&c, key, sizeof(key)))
	{
		if (!strcmp(key, "format"))
		{
			if (!json_read_string(&c, str, sizeof(str)))
				break;
			if (strcmp(str, "beehive"))
				return (BEEHIVE_NOT_A_HIVE);
			have_format = 1;
		}
		else if (!strcmp(key, "version"))
		{
			if (!json_read_uint(&c, &v))
				break;
			if (v != BEEHIVE_FORMAT_VERSION)
				return (set_err(err, err_size, "pack uses a newer Beehive format version; update the core"));
			have_version = 1;
		}
		else if (!strcmp(key, "title"))
		{
			if (!json_read_string(&c, hv->title, sizeof(hv->title)))
				break;
		}
		else if (!strcmp(key, "rom"))
		{
			if (!json_object_begin(&c))
				break;
			while (json_object_next(&c, key, sizeof(key)))
			{
				if (!strcmp(key, "path"))
				{
					if (!json_read_string(&c, str, sizeof(str)))
						break;
					if (!path_ok(str))
						return (set_err(err, err_size, "invalid ROM path"));
					hv->rom_entry = find_entry(hv, str);
					if (hv->rom_entry < 0)
						return (set_err(err, err_size, "the ROM listed in the manifest is missing"));
					have_rom = 1;
				}
				else
					json_skip_value(&c);
			}
		}
		else if (!strcmp(key, "data"))
		{
			int have_path = 0, have_codec = 0, have_size = 0;

			if (!json_object_begin(&c))
				break;
			while (json_object_next(&c, key, sizeof(key)))
			{
				if (!strcmp(key, "path"))
				{
					if (!json_read_string(&c, str, sizeof(str)))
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
					if (!json_read_string(&c, str, sizeof(str)))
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
					if (!json_read_uint(&c, &v) || v > 0xFFFFFFFFu)
						return (set_err(err, err_size, "data file too large for MSU-1"));
					hv->data_size = (uint32_t) v;
					have_size = 1;
				}
				else
					json_skip_value(&c);
			}
			if (c.err)
				break;
			if (!have_path || !have_codec || !have_size)
				return (set_err(err, err_size, "the data entry is missing a required field"));
			hv->has_data = 1;
		}
		else if (!strcmp(key, "tracks"))
		{
			if (!json_array_begin(&c))
				break;
			while (json_array_next(&c))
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
			json_skip_value(&c);
	}

	if (c.err || !json_at_end(&c))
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
	d->cbuf     = (uint8_t *) malloc(max_c ? max_c : 1);
	d->frame    = (uint8_t *) malloc(max_d ? max_d : 1);
	if (!d->dctx_mem || !d->cbuf || !d->frame)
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
	uint32_t	c_len = d->c_off[i + 1] - d->c_off[i];
	uint32_t	d_len = d->d_off[i + 1] - d->d_off[i];
	size_t		got;

	if (d->cached == (long) i)
		return (1);
	d->cached = -1;
	if (zip_file_read(&d->zf, d->c_off[i], d->cbuf, c_len) != c_len)
		return (0);
	got = ZSTD_decompressDCtx(d->dctx, d->frame, d_len, d->cbuf, c_len);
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
	hv->is_open = 1;
	result = parse_manifest(hv, (const char *) manifest, len, err, err_size);
	free(manifest);

	/* The data file's reader and all its buffers are set up now, at load,
	   so reading it during play never allocates. */
	if (result == BEEHIVE_OK && hv->has_data && !data_open(hv, err, err_size))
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
	if (hv->is_open)
		zip_archive_close(&hv->ar);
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

static int codec_supported (int codec)
{
	/* Tracks: uncompressed only so far; FLAC and Vorbis come next. */
	return (codec == BEEHIVE_CODEC_PCM || codec == BEEHIVE_CODEC_RAW ||
	        codec == BEEHIVE_CODEC_ZSTD);
}

int beehive_unsupported_tracks (const struct beehive *hv)
{
	int	i, n = 0;

	for (i = 0; i < hv->track_count; i++)
		if (!codec_supported(hv->tracks[i].codec))
			n++;
	return (n);
}

int beehive_data_supported (const struct beehive *hv)
{
	return (hv->has_data && hv->data != NULL);
}
