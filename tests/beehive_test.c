/* Regression test for Beehive (.hive) content.
 *
 * Writes .hive files (stored zips with a manifest, a generated ROM, an MSU-1
 * data file and a PCM track) and loads them through the libretro API. The
 * ROM reads the MSU-1 ID, reads bytes through the data port, selects a
 * missing track and then plays track 1, leaving what it saw in WRAM:
 *
 *   $0000-$0005  MSU-1 ID ("S-MSU1" when MSU-1 is mapped)
 *   $0008        status after selecting missing track 9
 *   $0009        status after playing track 1
 *   $000A        $42 once the program has finished
 *   $0010-$001F  16 data bytes read from offset DATA_SEEK
 *   $0020-$002F  16 data bytes read from DATA_SEEK2, which straddles a
 *                boundary between two zstd frames
 *
 * Track 1 is constant DC (left TRACK_L, right TRACK_R), so the audio output
 * shows directly whether it plays and which copy of it was used.
 *
 * The data file is stored raw in one hive and in zstd's seekable format in
 * another. The zstd frames are written with raw blocks, uncompressed blocks
 * of the zstd format, so the test needs no compressor yet still exercises
 * the seek table, frame lookup and frame decoding.
 *
 * usage: beehive_test <core library> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "libretro.h"

#define ROM_SIZE      0x40000
#define DATA_SIZE     (0x20000 + 1000)  /* last zstd frame is a short one */
#define DATA_SEEK     0x00012345UL
#define DATA_SEEK2    0x00013FF8UL      /* frame boundary at 0x14000 */
#define ZSTD_FRAME    0x4000
#define TRACK_FRAMES  44100
#define TRACK_L       8000
#define TRACK_R       (-4000)

#define HIVE_PATH     "./bh_test.hive"
#define BROKEN_PATH   "./bh_broken.hive"
#define LOOSE_PATH    "./bh_test-1.pcm"
#define PLAIN_PATH    "./bh_plain.sfc"
#define FUTURE_PATH   "./bh_future.hive"
#define ZSTD_PATH     "./bh_zstd.hive"
#define BADZSTD_PATH  "./bh_badzstd.hive"

enum { DATA_RAW, DATA_ZSTD, DATA_ZSTD_BAD_TABLE };

static int failures = 0;

static struct
{
   void   (*set_environment)(retro_environment_t);
   void   (*set_video_refresh)(retro_video_refresh_t);
   void   (*set_audio_sample)(retro_audio_sample_t);
   void   (*set_audio_sample_batch)(retro_audio_sample_batch_t);
   void   (*set_input_poll)(retro_input_poll_t);
   void   (*set_input_state)(retro_input_state_t);
   void   (*init)(void);
   void   (*deinit)(void);
   bool   (*load_game)(const struct retro_game_info*);
   void   (*unload_game)(void);
   void   (*run)(void);
   void  *(*get_memory_data)(unsigned);
} core;

/* ---- frontend callbacks ------------------------------------------------ */

static int     need_fullpath_hive = 0;
static char    last_message[256];
static long    audio_frames;
static int     audio_min_l, audio_max_l, audio_min_r, audio_max_r;

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
      {
         const struct retro_system_content_info_override *o =
            (const struct retro_system_content_info_override*)data;
         for (; o && o->extensions; o++)
            if (strstr(o->extensions, "hive") && o->need_fullpath)
               need_fullpath_hive = 1;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         ((struct retro_variable*)data)->value = NULL;
         return false;
      case RETRO_ENVIRONMENT_SET_MESSAGE:
      {
         const struct retro_message *m = (const struct retro_message*)data;
         strncpy(last_message, m->msg ? m->msg : "", sizeof(last_message) - 1);
         return true;
      }
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      default:
         break;
   }
   return false;
}

static void video_cb(const void *data, unsigned width, unsigned height,
      size_t pitch)
{
   (void)data; (void)width; (void)height; (void)pitch;
}

static void audio_cb(int16_t left, int16_t right)
{
   (void)left; (void)right;
}

static void audio_reset(void)
{
   audio_frames = 0;
   audio_min_l  = audio_min_r =  40000;
   audio_max_l  = audio_max_r = -40000;
}

static size_t audio_batch_cb(const int16_t *data, size_t frames)
{
   size_t i;
   for (i = 0; i < frames; i++)
   {
      int l = data[i * 2], r = data[i * 2 + 1];
      if (l < audio_min_l) audio_min_l = l;
      if (l > audio_max_l) audio_max_l = l;
      if (r < audio_min_r) audio_min_r = r;
      if (r > audio_max_r) audio_max_r = r;
   }
   audio_frames += (long)frames;
   return frames;
}

static void input_poll_cb(void) { }

static int16_t input_state_cb(unsigned port, unsigned device,
      unsigned index, unsigned id)
{
   (void)port; (void)device; (void)index; (void)id;
   return 0;
}

/* dlsym() hands back an object pointer; C89 has no cast from it to a
 * function pointer, so store it through the pointer's own bytes. */
static void core_sym(void *lib, const char *name, void *dst)
{
#ifdef _WIN32
   FARPROC sym = GetProcAddress((HMODULE)lib, name);
#else
   void *sym   = dlsym(lib, name);
#endif
   if (!sym)
   {
      printf("missing symbol %s\n", name);
      exit(1);
   }
   memcpy(dst, &sym, sizeof(sym));
}

#define CORE_SYM(field, name) core_sym(lib, name, &core.field);

static void core_open(const char *path)
{
#ifdef _WIN32
   void *lib = (void*)LoadLibraryA(path);
#else
   void *lib = dlopen(path, RTLD_NOW);
#endif
   if (!lib)
   {
      printf("cannot load %s\n", path);
      exit(1);
   }
   CORE_SYM(set_environment,        "retro_set_environment")
   CORE_SYM(set_video_refresh,      "retro_set_video_refresh")
   CORE_SYM(set_audio_sample,       "retro_set_audio_sample")
   CORE_SYM(set_audio_sample_batch, "retro_set_audio_sample_batch")
   CORE_SYM(set_input_poll,         "retro_set_input_poll")
   CORE_SYM(set_input_state,        "retro_set_input_state")
   CORE_SYM(init,                   "retro_init")
   CORE_SYM(deinit,                 "retro_deinit")
   CORE_SYM(load_game,              "retro_load_game")
   CORE_SYM(unload_game,            "retro_unload_game")
   CORE_SYM(run,                    "retro_run")
   CORE_SYM(get_memory_data,        "retro_get_memory_data")
}

/* ---- content ----------------------------------------------------------- */

static unsigned char data_byte(unsigned long i)
{
   return (unsigned char)((i ^ (i >> 8) ^ (i >> 16) ^ 0x5A) & 0xFF);
}

/* LoROM image running the MSU-1 probe program described at the top. */
static void rom_build(unsigned char *rom)
{
   static const unsigned char prog[] = {
      0x78,                         /* SEI                        */
      0x18, 0xFB,                   /* CLC : XCE (A, X 8-bit)     */
      0xAD, 0x02, 0x20, 0x8D, 0x00, 0x00, /* ID -> $0000-$0005    */
      0xAD, 0x03, 0x20, 0x8D, 0x01, 0x00,
      0xAD, 0x04, 0x20, 0x8D, 0x02, 0x00,
      0xAD, 0x05, 0x20, 0x8D, 0x03, 0x00,
      0xAD, 0x06, 0x20, 0x8D, 0x04, 0x00,
      0xAD, 0x07, 0x20, 0x8D, 0x05, 0x00,
      0xA9, 0x45, 0x8D, 0x00, 0x20, /* seek data to $00012345     */
      0xA9, 0x23, 0x8D, 0x01, 0x20,
      0xA9, 0x01, 0x8D, 0x02, 0x20,
      0xA9, 0x00, 0x8D, 0x03, 0x20,
      0xA2, 0x00,                   /* LDX #0                     */
      0xAD, 0x01, 0x20,             /* -: LDA $2001               */
      0x9D, 0x10, 0x00,             /*    STA $0010,X             */
      0xE8,                         /*    INX                     */
      0xE0, 0x10,                   /*    CPX #16                 */
      0xD0, 0xF5,                   /*    BNE -                   */
      0xA9, 0xF8, 0x8D, 0x00, 0x20, /* seek data to $00013FF8     */
      0xA9, 0x3F, 0x8D, 0x01, 0x20,
      0xA9, 0x01, 0x8D, 0x02, 0x20,
      0xA9, 0x00, 0x8D, 0x03, 0x20,
      0xA2, 0x00,                   /* LDX #0                     */
      0xAD, 0x01, 0x20,             /* -: LDA $2001               */
      0x9D, 0x20, 0x00,             /*    STA $0020,X             */
      0xE8,                         /*    INX                     */
      0xE0, 0x10,                   /*    CPX #16                 */
      0xD0, 0xF5,                   /*    BNE -                   */
      0xA9, 0xFF, 0x8D, 0x06, 0x20, /* volume $FF                 */
      0xA9, 0x09, 0x8D, 0x04, 0x20, /* select missing track 9     */
      0xA9, 0x00, 0x8D, 0x05, 0x20,
      0xAD, 0x00, 0x20, 0x8D, 0x08, 0x00, /* status -> $0008      */
      0xA9, 0x01, 0x8D, 0x04, 0x20, /* select track 1             */
      0xA9, 0x00, 0x8D, 0x05, 0x20,
      0x2C, 0x00, 0x20,             /* -: BIT $2000               */
      0x70, 0xFB,                   /*    BVS - (audio busy)      */
      0xA9, 0x03, 0x8D, 0x07, 0x20, /* play + repeat              */
      0xAD, 0x00, 0x20, 0x8D, 0x09, 0x00, /* status -> $0009      */
      0xA9, 0x42, 0x8D, 0x0A, 0x00, /* done marker -> $000A       */
      0x80, 0xFE                    /* -: BRA -                   */
   };
   unsigned char *hdr = rom + 0x7FC0;
   unsigned sum       = 0;
   unsigned i;

   memset(rom, 0xFF, ROM_SIZE);
   memcpy(rom, prog, sizeof(prog));
   memcpy(hdr, "BEEHIVE TEST         ", 21);
   hdr[0x15] = 0x20;
   hdr[0x16] = 0x00;
   hdr[0x17] = 0x08;
   hdr[0x18] = 0x00;
   hdr[0x19] = 0x01;
   hdr[0x1A] = 0x33;
   hdr[0x1B] = 0x00;
   for (i = 0x7FE0; i < 0x8000; i += 2)
   {
      rom[i]     = 0x00;
      rom[i + 1] = 0x80;
   }
   hdr[0x1C] = 0xFF;
   hdr[0x1D] = 0xFF;
   hdr[0x1E] = 0x00;
   hdr[0x1F] = 0x00;
   for (i = 0; i < ROM_SIZE; i++)
      sum += rom[i];
   sum      &= 0xFFFF;
   hdr[0x1E] = (unsigned char)(sum & 0xFF);
   hdr[0x1F] = (unsigned char)(sum >> 8);
   hdr[0x1C] = (unsigned char)((sum ^ 0xFFFF) & 0xFF);
   hdr[0x1D] = (unsigned char)((sum ^ 0xFFFF) >> 8);
}

/* An MSU-1 .pcm of constant DC. Returns a malloc'd buffer. */
static unsigned char *pcm_build(int left, int right, unsigned long *len)
{
   unsigned long  n = 8 + (unsigned long)TRACK_FRAMES * 4, i;
   unsigned char *p = (unsigned char*)malloc(n);

   memcpy(p, "MSU1", 4);
   p[4] = p[5] = p[6] = p[7] = 0;   /* loop at frame 0 */
   for (i = 8; i < n; i += 4)
   {
      p[i]     = (unsigned char)(left & 0xFF);
      p[i + 1] = (unsigned char)((left >> 8) & 0xFF);
      p[i + 2] = (unsigned char)(right & 0xFF);
      p[i + 3] = (unsigned char)((right >> 8) & 0xFF);
   }
   *len = n;
   return p;
}

/* ---- a stored-only zip writer ------------------------------------------ */

struct zip_out
{
   FILE          *f;
   unsigned long  off;
   int            count;
   struct { char name[64]; unsigned long crc, size, off; } e[8];
};

static unsigned long crc32_buf(const unsigned char *p, unsigned long n)
{
   unsigned long crc = 0xFFFFFFFFUL, i;
   int k;
   for (i = 0; i < n; i++)
   {
      crc ^= p[i];
      for (k = 0; k < 8; k++)
         crc = (crc >> 1) ^ (0xEDB88320UL & (0UL - (crc & 1)));
   }
   return crc ^ 0xFFFFFFFFUL;
}

static void put16(FILE *f, unsigned v)
{
   fputc((int)(v & 0xFF), f);
   fputc((int)((v >> 8) & 0xFF), f);
}

static void put32(FILE *f, unsigned long v)
{
   put16(f, (unsigned)(v & 0xFFFF));
   put16(f, (unsigned)((v >> 16) & 0xFFFF));
}

static void zip_begin(struct zip_out *z, const char *path)
{
   memset(z, 0, sizeof(*z));
   z->f = fopen(path, "wb");
   if (!z->f)
   {
      printf("cannot write %s\n", path);
      exit(1);
   }
}

static void zip_add(struct zip_out *z, const char *name,
      const unsigned char *data, unsigned long size)
{
   unsigned long crc = crc32_buf(data, size);
   size_t        nl  = strlen(name);

   strcpy(z->e[z->count].name, name);
   z->e[z->count].crc  = crc;
   z->e[z->count].size = size;
   z->e[z->count].off  = z->off;
   z->count++;

   put32(z->f, 0x04034B50UL);
   put16(z->f, 20); put16(z->f, 0); put16(z->f, 0);   /* version, flags, stored */
   put16(z->f, 0);  put16(z->f, 0x21);                /* time, date (1980-01-01) */
   put32(z->f, crc); put32(z->f, size); put32(z->f, size);
   put16(z->f, (unsigned)nl); put16(z->f, 0);
   fwrite(name, 1, nl, z->f);
   fwrite(data, 1, size, z->f);
   z->off += 30 + nl + size;
}

static void zip_end(struct zip_out *z)
{
   unsigned long cd_off = z->off, cd_size = 0;
   int i;

   for (i = 0; i < z->count; i++)
   {
      size_t nl = strlen(z->e[i].name);
      put32(z->f, 0x02014B50UL);
      put16(z->f, 20); put16(z->f, 20); put16(z->f, 0); put16(z->f, 0);
      put16(z->f, 0);  put16(z->f, 0x21);
      put32(z->f, z->e[i].crc); put32(z->f, z->e[i].size); put32(z->f, z->e[i].size);
      put16(z->f, (unsigned)nl); put16(z->f, 0); put16(z->f, 0);
      put16(z->f, 0); put16(z->f, 0); put32(z->f, 0);
      put32(z->f, z->e[i].off);
      fwrite(z->e[i].name, 1, nl, z->f);
      cd_size += 46 + nl;
   }
   put32(z->f, 0x06054B50UL);
   put16(z->f, 0); put16(z->f, 0);
   put16(z->f, (unsigned)z->count); put16(z->f, (unsigned)z->count);
   put32(z->f, cd_size); put32(z->f, cd_off);
   put16(z->f, 0);
   fclose(z->f);
}

static void le32_put(unsigned char *p, unsigned long v)
{
   p[0] = (unsigned char)(v & 0xFF);
   p[1] = (unsigned char)((v >> 8) & 0xFF);
   p[2] = (unsigned char)((v >> 16) & 0xFF);
   p[3] = (unsigned char)((v >> 24) & 0xFF);
}

/* The data file in zstd's seekable format: one zstd frame per ZSTD_FRAME
   bytes, each a single raw block, then the seek table. Returns a malloc'd
   buffer. bad_table writes a seek table whose sizes don't add up. */
static unsigned char *zstd_seekable_build(const unsigned char *src,
      unsigned long n, int bad_table, unsigned long *out_len)
{
   unsigned long  frames = (n + ZSTD_FRAME - 1) / ZSTD_FRAME;
   unsigned long  cap    = n + frames * 12 + 8 + frames * 8 + 9;
   unsigned char *out    = (unsigned char*)malloc(cap);
   unsigned char *table  = (unsigned char*)malloc(frames * 8);
   unsigned long  pos = 0, i;

   for (i = 0; i < frames; i++)
   {
      unsigned long len = (n - i * ZSTD_FRAME < ZSTD_FRAME) ? n - i * ZSTD_FRAME : ZSTD_FRAME;
      unsigned long blk = 1 | (len << 3);   /* last block, type raw, size */

      le32_put(out + pos, 0xFD2FB528UL);    /* zstd frame magic */
      out[pos + 4] = 0xA0;                  /* single segment, 4-byte content size */
      le32_put(out + pos + 5, len);
      out[pos + 9]  = (unsigned char)(blk & 0xFF);
      out[pos + 10] = (unsigned char)((blk >> 8) & 0xFF);
      out[pos + 11] = (unsigned char)((blk >> 16) & 0xFF);
      memcpy(out + pos + 12, src + i * ZSTD_FRAME, len);
      le32_put(table + i * 8, 12 + len + (bad_table && i == 0 ? 1 : 0));
      le32_put(table + i * 8 + 4, len);
      pos += 12 + len;
   }
   le32_put(out + pos, 0x184D2A5EUL);       /* skippable frame */
   le32_put(out + pos + 4, frames * 8 + 9);
   memcpy(out + pos + 8, table, frames * 8);
   pos += 8 + frames * 8;
   le32_put(out + pos, frames);
   out[pos + 4] = 0;                        /* no checksums */
   le32_put(out + pos + 5, 0x8F92EAB1UL);
   pos += 9;
   free(table);
   *out_len = pos;
   return out;
}

/* track_codec "pcm" stores a real track; anything else stores a stand-in
   entry under that codec name, for codecs this core can't decode. */
static void hive_write(const char *path, int version, const char *track_codec,
      int data_mode)
{
   static unsigned char rom[ROM_SIZE];
   static unsigned char data[DATA_SIZE];
   char                 manifest[1024];
   unsigned char       *pcm, *zst = NULL;
   unsigned long        pcm_len, zst_len = 0, i;
   struct zip_out       z;

   rom_build(rom);
   for (i = 0; i < DATA_SIZE; i++)
      data[i] = data_byte(i);
   pcm = pcm_build(TRACK_L, TRACK_R, &pcm_len);
   if (data_mode != DATA_RAW)
      zst = zstd_seekable_build(data, DATA_SIZE, data_mode == DATA_ZSTD_BAD_TABLE, &zst_len);

   sprintf(manifest,
      "{\n"
      "  \"format\": \"beehive\",\n"
      "  \"version\": %d,\n"
      "  \"title\": \"Beehive \\\"test\\\" \\u00e9\",\n"
      "  \"rom\": { \"path\": \"rom.sfc\", \"sha1\": \"unused\" },\n"
      "  \"data\": { \"path\": \"%s\", \"codec\": \"%s\", \"size\": %d, \"sha1\": \"unused\" },\n"
      "  \"future_field\": { \"nested\": [1, 2.5e3, true, null, \"x\"] },\n"
      "  \"tracks\": [\n"
      "    { \"number\": 1, \"path\": \"tracks/1.pcm\", \"codec\": \"%s\", \"samples\": %d, \"loop\": 0 }\n"
      "  ]\n"
      "}\n", version,
      zst ? "data.msu.zst" : "data.msu", zst ? "zstd-seekable" : "raw", DATA_SIZE,
      track_codec, TRACK_FRAMES);

   zip_begin(&z, path);
   zip_add(&z, "manifest.json", (const unsigned char*)manifest, (unsigned long)strlen(manifest));
   zip_add(&z, "rom.sfc", rom, ROM_SIZE);
   if (zst)
      zip_add(&z, "data.msu.zst", zst, zst_len);
   else
      zip_add(&z, "data.msu", data, DATA_SIZE);
   zip_add(&z, "tracks/1.pcm", pcm, pcm_len);
   zip_end(&z);
   free(pcm);
   free(zst);
}

static unsigned char *file_read(const char *path, long *len)
{
   FILE          *f = fopen(path, "rb");
   unsigned char *b;
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   *len = ftell(f);
   fseek(f, 0, SEEK_SET);
   b = (unsigned char*)malloc((size_t)*len);
   if (fread(b, 1, (size_t)*len, f) != (size_t)*len)
   {
      free(b);
      b = NULL;
   }
   fclose(f);
   return b;
}

/* ---- checks ------------------------------------------------------------ */

static void check(int ok, const char *what)
{
   if (!ok)
      failures++;
   printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
}

static unsigned char *wram;

static void run_frames(int n)
{
   int i;
   for (i = 0; i < n; i++)
      core.run();
}

static int load(const char *path, const void *data, size_t size)
{
   struct retro_game_info info;

   memset(&info, 0, sizeof(info));
   info.path = path;
   info.data = data;
   info.size = size;
   if (!core.load_game(&info))
      return 0;
   wram = (unsigned char*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   /* Results from a previous load must not pass for this one's. */
   memset(wram, 0, 0x20);
   return 1;
}

static int msu1_mapped(void)
{
   return memcmp(wram, "S-MSU1", 6) == 0;
}

static int data_read_ok(unsigned at, unsigned long seek)
{
   int i;
   for (i = 0; i < 16; i++)
      if (wram[at + i] != data_byte(seek + (unsigned long)i))
         return 0;
   return 1;
}

/* Runs a while and checks the output is the track's DC (SPC is silent). */
static int plays_dc(int left, int right)
{
   run_frames(5);
   audio_reset();
   run_frames(20);
   return audio_frames > 0 &&
          audio_min_l >= left - 2  && audio_max_l <= left + 2 &&
          audio_min_r >= right - 2 && audio_max_r <= right + 2;
}

/* The whole probe: MSU-1 mapped, data port, missing track, track 1 plays. */
static void check_hive_session(const char *how)
{
   char what[128];

   run_frames(2);
   sprintf(what, "%s: program finished", how);
   check(wram[0x0A] == 0x42, what);
   sprintf(what, "%s: MSU-1 detected (ID reads S-MSU1)", how);
   check(msu1_mapped(), what);
   sprintf(what, "%s: data port reads the data file", how);
   check(data_read_ok(0x10, DATA_SEEK), what);
   sprintf(what, "%s: data read across a frame boundary", how);
   check(data_read_ok(0x20, DATA_SEEK2), what);
   sprintf(what, "%s: missing track sets audio error", how);
   check((wram[0x08] & 0x08) != 0, what);
   sprintf(what, "%s: track 1 plays with no error", how);
   check(wram[0x09] == (0x02 | 0x10 | 0x20), what);
   sprintf(what, "%s: track 1 audio comes from the hive", how);
   check(plays_dc(TRACK_L, TRACK_R), what);
}

int main(int argc, char **argv)
{
   unsigned char *hive;
   long           hive_len;

   if (argc < 2)
   {
      printf("usage: %s <core library>\n", argv[0]);
      return 1;
   }

   hive_write(HIVE_PATH, 1, "pcm", DATA_RAW);
   hive_write(BROKEN_PATH, 99, "pcm", DATA_RAW);
   hive_write(FUTURE_PATH, 1, "vorbis", DATA_RAW);
   hive_write(ZSTD_PATH, 1, "pcm", DATA_ZSTD);
   hive_write(BADZSTD_PATH, 1, "pcm", DATA_ZSTD_BAD_TABLE);
   remove(LOOSE_PATH);

   core_open(argv[1]);
   core.set_environment(env_cb);
   core.set_video_refresh(video_cb);
   core.set_audio_sample(audio_cb);
   core.set_audio_sample_batch(audio_batch_cb);
   core.set_input_poll(input_poll_cb);
   core.set_input_state(input_state_cb);
   core.init();

   check(need_fullpath_hive, "core asks for the path of .hive content");

   /* The frontend honours the override: path only. */
   last_message[0] = '\0';
   check(load(HIVE_PATH, NULL, 0), "hive loads by path");
   check(last_message[0] == '\0', "no warning on screen for a playable hive");
   check_hive_session("path only");
   core.unload_game();

   /* A frontend that ignores the override reads the file and passes both. */
   hive = file_read(HIVE_PATH, &hive_len);
   check(hive && load(HIVE_PATH, hive, (size_t)hive_len), "hive loads by path + data");
   check_hive_session("path + data");
   core.unload_game();
   free(hive);

   /* The data file in zstd's seekable format reads the same bytes. */
   check(load(ZSTD_PATH, NULL, 0), "hive with a zstd data file loads");
   check_hive_session("zstd data");
   core.unload_game();

   /* A damaged seek table is refused at load rather than feeding the game
      wrong bytes later. */
   check(!load(BADZSTD_PATH, NULL, 0), "corrupt zstd seek table is refused");

   /* A loose track next to the hive overrides the one inside it. */
   {
      unsigned long  len;
      unsigned char *pcm = pcm_build(-TRACK_L, -TRACK_R, &len);
      FILE          *f   = fopen(LOOSE_PATH, "wb");
      fwrite(pcm, 1, len, f);
      fclose(f);
      free(pcm);
   }
   check(load(HIVE_PATH, NULL, 0), "hive loads with a loose track beside it");
   run_frames(2);
   check(plays_dc(-TRACK_L, -TRACK_R), "loose track overrides the hive's track");
   core.unload_game();
   remove(LOOSE_PATH);

   /* A track in a codec this build can't decode: the game sees it missing
      (and typically falls back to its own music), and the player is told
      on screen why. */
   last_message[0] = '\0';
   check(load(FUTURE_PATH, NULL, 0), "hive with an undecodable track still loads");
   run_frames(2);
   check(msu1_mapped() && (wram[0x09] & 0x08) != 0,
         "undecodable track reports audio error to the game");
   check(strstr(last_message, "1 of 1 MSU-1 tracks") != NULL,
         "undecodable track is reported on screen");
   core.unload_game();

   /* A pack from a newer format version is refused, not half-loaded. */
   check(!load(BROKEN_PATH, NULL, 0), "unknown format version is refused");

   /* A plain ROM still loads normally, and without the hive its MSU-1
      media are gone. */
   {
      static unsigned char rom[ROM_SIZE];
      rom_build(rom);
      check(load(PLAIN_PATH, rom, ROM_SIZE), "plain ROM still loads after a hive");
      run_frames(2);
      check(wram[0x0A] == 0x42 && !msu1_mapped(), "plain ROM has no MSU-1");
      core.unload_game();
   }

   core.deinit();
   remove(HIVE_PATH);
   remove(BROKEN_PATH);
   remove(FUTURE_PATH);
   remove(ZSTD_PATH);
   remove(BADZSTD_PATH);

   if (failures)
   {
      printf("%d check(s) failed\n", failures);
      return 1;
   }
   printf("all checks passed\n");
   return 0;
}
