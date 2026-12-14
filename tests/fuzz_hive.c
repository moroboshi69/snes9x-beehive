/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/* Mutation fuzzer for the .hive reader and the three decoders.

   Not part of `make check`: it needs a compiler with AddressSanitizer and
   UndefinedBehaviorSanitizer (clang or gcc on Linux/macOS). Build and run:

     make -C tests fuzz                 # builds tests/fuzz_hive
     tests/fuzz_hive 240 /tmp/fz a.hive b.hive ...

   Each round takes a seed pack, corrupts it (bit flips, random runs,
   extreme u32 values, JSON punctuation, truncation, copied blocks; biased
   toward the manifest and the zip directory), writes it to <out dir>,
   opens it with mapping on or off, then reads the ROM, every track
   (sequentially, at random offsets and at the loop point) and the data
   file. A sanitizer report aborts the run with the input left in
   <out dir>/current.hive; a round over 10 s is saved as hang-*.hive.

   Seeds: small packs with every codec, e.g. made by the packager from a
   folder with a ROM, a .msu and two short .pcm tracks, packed three ways
   (-p handheld, -p archival, --audio pcm --data raw).

   usage: fuzz_hive <seconds> <out dir> <seed.hive>...  */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#include "beehive.h"

static unsigned char *cur; static long cur_len; static const char *outdir; static char tmp[512];
static unsigned long rng = 2463534242UL;
static unsigned long rnd(void)   /* xorshift32 */
{
   rng ^= (rng << 13) & 0xFFFFFFFFUL; rng ^= rng >> 17; rng ^= (rng << 5) & 0xFFFFFFFFUL;
   return rng;
}

static void save(const char *why)
{
   char p[600]; FILE *f; sprintf(p, "%s/%s-%lu.hive", outdir, why, (unsigned long)time(NULL));
   f = fopen(p, "wb"); if (f) { fwrite(cur, 1, cur_len, f); fclose(f); }
   fprintf(stderr, "saved %s\n", p);
}
static void on_alarm(int s) { (void)s; save("hang"); _exit(3); }

static void mutate(unsigned char *b, long *n)
{
   int k, m = 1 + (int)(rnd() % 4);
   for (k = 0; k < m; k++)
   {
      long pos; unsigned r = (unsigned)(rnd() % 100);
      /* Bias toward the manifest (first ~1 KB) and the zip directory (end). */
      if (r < 35) pos = (long)(rnd() % (*n < 1200 ? *n : 1200));
      else if (r < 50) pos = *n - 1 - (long)(rnd() % (*n < 600 ? *n : 600));
      else pos = (long)(rnd() % *n);
      switch (rnd() % 8)
      {
         case 0: b[pos] ^= (unsigned char)(1 << (rnd() % 8)); break;
         case 1: b[pos] = (unsigned char)rnd(); break;
         case 2: { static const unsigned char v[] = {0,1,0x7F,0x80,0xFF,'9','0','-','"','{','}','[',']',','}; b[pos] = v[rnd() % sizeof v]; break; }
         case 3: if (pos + 4 <= *n) { unsigned long v = (rnd() & 1) ? 0xFFFFFFFFUL : (rnd() & 1) ? 0x7FFFFFFFUL : rnd(); b[pos]=(unsigned char)v; b[pos+1]=(unsigned char)(v>>8); b[pos+2]=(unsigned char)(v>>16); b[pos+3]=(unsigned char)(v>>24);} break;
         case 4: { long len = 1 + (long)(rnd() % 64), i; for (i = 0; i < len && pos + i < *n; i++) b[pos + i] = (unsigned char)rnd(); break; }
         case 5: if (pos > 64 && (rnd() % 4) == 0) *n = pos; break;          /* truncate */
         case 6: { long src = (long)(rnd() % *n), len = 1 + (long)(rnd() % 256); if (src + len <= *n && pos + len <= *n) memmove(b + pos, b + src, len); break; }
         default: if (pos < 1200 && b[pos] >= '0' && b[pos] <= '9') b[pos] = (unsigned char)('0' + rnd() % 10); else b[pos] ^= 0x20; break;
      }
   }
}

static void exercise(int mapping)
{
   struct beehive hv; char err[256]; int i, r; unsigned char buf[8192]; uint32_t len;
   beehive_set_mapping(mapping);
   r = beehive_open(&hv, tmp, err, sizeof err);
   if (r != BEEHIVE_OK) { beehive_close(&hv); return; }
   free(beehive_read_rom(&hv, &len));
   beehive_unsupported_tracks(&hv);
   for (i = 0; i < hv.track_count; i++)
   {
      const struct beehive_track *t = &hv.tracks[i]; uint64_t size = 8 + (uint64_t)t->samples * 4, off; int s;
      beehive_find_track(&hv, t->number);
      if (!beehive_track_open(&hv, t)) continue;
      for (off = 0; off < size && off < 2000000; off += sizeof buf) beehive_track_read(&hv, (uint32_t)off, buf, sizeof buf);
      for (s = 0; s < 12; s++) beehive_track_read(&hv, (uint32_t)(rnd() % (size + 64)), buf, (uint32_t)(rnd() % sizeof buf));
      beehive_track_read(&hv, 8 + t->loop * 4, buf, 64);
      beehive_track_close(&hv);
   }
   if (beehive_data_supported(&hv))
   {
      uint32_t off; int s;
      for (off = 0; off < hv.data_size && off < 4000000; off += sizeof buf) beehive_data_read(&hv, off, buf, sizeof buf);
      for (s = 0; s < 32; s++) beehive_data_read(&hv, (uint32_t)(rnd() % ((uint64_t)hv.data_size + 64)), buf, (uint32_t)(rnd() % sizeof buf));
   }
   beehive_close(&hv);
}

int main(int argc, char **argv)
{
   unsigned char *seed[8]; long seed_len[8]; int nseeds = argc - 3, i; long iter = 0, opened = 0;
   time_t end = time(NULL) + atol(argv[1]);
   outdir = argv[2]; sprintf(tmp, "%s/current.hive", outdir);
   rng ^= ((unsigned long)getpid() * 2654435761UL) & 0xFFFFFFFFUL;
   if (!rng) rng = 1;
   for (i = 0; i < nseeds; i++) { FILE *f = fopen(argv[3 + i], "rb"); fseek(f, 0, SEEK_END); seed_len[i] = ftell(f); fseek(f, 0, SEEK_SET); seed[i] = malloc(seed_len[i]); fread(seed[i], 1, seed_len[i], f); fclose(f); }
   cur = malloc(1 << 20);
   signal(SIGALRM, on_alarm);
   while (time(NULL) < end)
   {
      FILE *f; struct beehive hv; char err[256];
      int s = (int)(rnd() % nseeds);
      memcpy(cur, seed[s], seed_len[s]); cur_len = seed_len[s];
      mutate(cur, &cur_len);
      f = fopen(tmp, "wb"); fwrite(cur, 1, cur_len, f); fclose(f);
      alarm(10);
      exercise((int)(iter & 1));
      alarm(0);
      if (beehive_open(&hv, tmp, err, sizeof err) == BEEHIVE_OK) opened++;
      beehive_close(&hv);
      iter++;
   }
   printf("%ld mutated packs, %ld still opened (and were fully read)\n", iter, opened);
   return 0;
}
