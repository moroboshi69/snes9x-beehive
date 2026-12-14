/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  Minimal JSON reader.

  A pull-style cursor over a JSON text held in memory, enough to read the
  Beehive manifest (manifest.json inside a .hive file): objects, arrays,
  strings, unsigned integers, and skipping any value it is not asked about.
  It never allocates; strings are unescaped into caller-provided buffers.

  Usage, for {"a": 1, "b": [ ... ]}:

      struct json_cur c;
      char key[32];
      beehive_json_init(&c, text, len);
      if (beehive_json_object_begin(&c))
          while (beehive_json_object_next(&c, key, sizeof(key)))
          {
              if (!strcmp(key, "a"))      beehive_json_read_uint(&c, &a);
              else                        beehive_json_skip_value(&c);
          }
      if (c.err) ...

  Any syntax error sets c.err and makes every later call fail, so callers can
  check once at the end.
 ***********************************************************************************/

#ifndef _JSON_MIN_H_
#define _JSON_MIN_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct json_cur
{
	const char	*p;
	const char	*end;
	int		 err;
	/* Per open object/array: 1 until its first member has been read. */
	unsigned char	 first[32];
	int		 depth;
};

void beehive_json_init (struct json_cur *c, const char *text, size_t len);

/* Objects: begin consumes '{'. next reads the following key and the ':' after
   it, leaving the cursor on the value; it returns 0 when the object ends. */
int  beehive_json_object_begin (struct json_cur *c);
int  beehive_json_object_next  (struct json_cur *c, char *key, size_t key_size);

/* Arrays: begin consumes '['. next returns 1 with the cursor on the next
   element, or 0 when the array ends. */
int  beehive_json_array_begin (struct json_cur *c);
int  beehive_json_array_next  (struct json_cur *c);

/* Values. Each reads one value at the cursor and returns 1, or sets err. A
   string longer than out_size - 1 is an error rather than a silent cut. */
int  beehive_json_read_string (struct json_cur *c, char *out, size_t out_size);
int  beehive_json_read_uint   (struct json_cur *c, uint64_t *out);
int  beehive_json_skip_value  (struct json_cur *c);

/* True once the whole text has been consumed (only whitespace left). */
int  beehive_json_at_end (struct json_cur *c);

#ifdef __cplusplus
}
#endif

#endif
