/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  Minimal JSON reader. See json_min.h.
 ***********************************************************************************/

#include <string.h>

#include "json_min.h"

#define JSON_MAX_DEPTH	((int) sizeof(((struct json_cur *) 0)->first))

static int json_fail (struct json_cur *c)
{
	c->err = 1;
	return (0);
}

static void json_ws (struct json_cur *c)
{
	while (c->p < c->end &&
	       (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r'))
		c->p++;
}

/* Skips whitespace and returns the next character without consuming it, or 0
   at the end of the text. */
static char json_peek (struct json_cur *c)
{
	json_ws(c);
	return ((c->p < c->end) ? *c->p : 0);
}

void beehive_json_init (struct json_cur *c, const char *text, size_t len)
{
	c->p     = text;
	c->end   = text + len;
	c->err   = 0;
	c->depth = 0;
	memset(c->first, 0, sizeof(c->first));
}

static int json_open (struct json_cur *c, char open)
{
	if (c->err)
		return (0);
	if (json_peek(c) != open)
		return (json_fail(c));
	if (c->depth >= JSON_MAX_DEPTH)
		return (json_fail(c));
	c->p++;
	c->first[c->depth++] = 1;
	return (1);
}

/* Shared by object_next and array_next: consumes the ',' between members or
   the closing bracket. Returns 1 if another member follows. */
static int json_member (struct json_cur *c, char close)
{
	char	ch;

	if (c->err || c->depth == 0)
		return (json_fail(c));

	ch = json_peek(c);
	if (ch == close)
	{
		c->p++;
		c->depth--;
		return (0);
	}
	if (c->first[c->depth - 1])
		c->first[c->depth - 1] = 0;
	else if (ch == ',')
		c->p++;
	else
		return (json_fail(c));

	if (json_peek(c) == close)	/* trailing comma */
		return (json_fail(c));
	return (1);
}

int beehive_json_object_begin (struct json_cur *c)
{
	return (json_open(c, '{'));
}

int beehive_json_object_next (struct json_cur *c, char *key, size_t key_size)
{
	if (!json_member(c, '}'))
		return (0);
	if (!beehive_json_read_string(c, key, key_size))
		return (0);
	if (json_peek(c) != ':')
		return (json_fail(c));
	c->p++;
	return (1);
}

int beehive_json_array_begin (struct json_cur *c)
{
	return (json_open(c, '['));
}

int beehive_json_array_next (struct json_cur *c)
{
	return (json_member(c, ']'));
}

static int json_hex (char ch)
{
	if (ch >= '0' && ch <= '9') return (ch - '0');
	if (ch >= 'a' && ch <= 'f') return (ch - 'a' + 10);
	if (ch >= 'A' && ch <= 'F') return (ch - 'A' + 10);
	return (-1);
}

/* Appends one Unicode code point as UTF-8. */
static int json_put_utf8 (char *out, size_t out_size, size_t *n, unsigned long cp)
{
	unsigned char	buf[4];
	size_t		len, i;

	if (cp < 0x80)         { buf[0] = (unsigned char) cp; len = 1; }
	else if (cp < 0x800)   { buf[0] = (unsigned char) (0xC0 | (cp >> 6));
	                         buf[1] = (unsigned char) (0x80 | (cp & 0x3F)); len = 2; }
	else if (cp < 0x10000) { buf[0] = (unsigned char) (0xE0 | (cp >> 12));
	                         buf[1] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
	                         buf[2] = (unsigned char) (0x80 | (cp & 0x3F)); len = 3; }
	else                   { buf[0] = (unsigned char) (0xF0 | (cp >> 18));
	                         buf[1] = (unsigned char) (0x80 | ((cp >> 12) & 0x3F));
	                         buf[2] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
	                         buf[3] = (unsigned char) (0x80 | (cp & 0x3F)); len = 4; }

	if (*n + len >= out_size)
		return (0);
	for (i = 0; i < len; i++)
		out[(*n)++] = (char) buf[i];
	return (1);
}

static int json_u4 (struct json_cur *c, unsigned long *out)
{
	int	i, h;

	if (c->end - c->p < 4)
		return (0);
	*out = 0;
	for (i = 0; i < 4; i++)
	{
		h = json_hex(c->p[i]);
		if (h < 0)
			return (0);
		*out = (*out << 4) | (unsigned long) h;
	}
	c->p += 4;
	return (1);
}

int beehive_json_read_string (struct json_cur *c, char *out, size_t out_size)
{
	size_t	n = 0;

	if (c->err || out_size == 0)
		return (json_fail(c));
	if (json_peek(c) != '"')
		return (json_fail(c));
	c->p++;

	while (c->p < c->end && *c->p != '"')
	{
		unsigned char	ch = (unsigned char) *c->p++;

		if (ch < 0x20)
			return (json_fail(c));
		if (ch != '\\')
		{
			if (n + 1 >= out_size)
				return (json_fail(c));
			out[n++] = (char) ch;
			continue;
		}
		if (c->p >= c->end)
			return (json_fail(c));
		ch = (unsigned char) *c->p++;
		switch (ch)
		{
			case '"':  case '\\': case '/': break;
			case 'b':  ch = '\b'; break;
			case 'f':  ch = '\f'; break;
			case 'n':  ch = '\n'; break;
			case 'r':  ch = '\r'; break;
			case 't':  ch = '\t'; break;
			case 'u':
			{
				unsigned long	cp, lo;

				if (!json_u4(c, &cp))
					return (json_fail(c));
				if (cp >= 0xD800 && cp <= 0xDBFF)
				{
					if (c->end - c->p < 2 || c->p[0] != '\\' || c->p[1] != 'u')
						return (json_fail(c));
					c->p += 2;
					if (!json_u4(c, &lo) || lo < 0xDC00 || lo > 0xDFFF)
						return (json_fail(c));
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				}
				else if (cp >= 0xDC00 && cp <= 0xDFFF)
					return (json_fail(c));
				if (cp == 0 || !json_put_utf8(out, out_size, &n, cp))
					return (json_fail(c));
				continue;
			}
			default:
				return (json_fail(c));
		}
		if (n + 1 >= out_size)
			return (json_fail(c));
		out[n++] = (char) ch;
	}

	if (c->p >= c->end)
		return (json_fail(c));
	c->p++;	/* closing quote */
	out[n] = '\0';
	return (1);
}

int beehive_json_read_uint (struct json_cur *c, uint64_t *out)
{
	uint64_t	v = 0;
	int		digits = 0;

	if (c->err)
		return (0);
	json_peek(c);
	while (c->p < c->end && *c->p >= '0' && *c->p <= '9')
	{
		unsigned d = (unsigned) (*c->p - '0');

		if (digits == 1 && v == 0)	/* no leading zeros */
			return (json_fail(c));
		if (v > (((uint64_t) 0 - 1) - d) / 10)
			return (json_fail(c));
		v = v * 10 + d;
		c->p++;
		digits++;
	}
	/* A fraction or exponent means this is not an unsigned integer. */
	if (!digits || (c->p < c->end && (*c->p == '.' || *c->p == 'e' || *c->p == 'E')))
		return (json_fail(c));
	*out = v;
	return (1);
}

static int json_literal (struct json_cur *c, const char *word)
{
	size_t	len = strlen(word);

	if ((size_t) (c->end - c->p) < len || memcmp(c->p, word, len) != 0)
		return (json_fail(c));
	c->p += len;
	return (1);
}

static int json_skip_number (struct json_cur *c)
{
	const char	*start;

	if (c->p < c->end && *c->p == '-')
		c->p++;
	start = c->p;
	while (c->p < c->end && *c->p >= '0' && *c->p <= '9')
		c->p++;
	if (c->p == start)
		return (json_fail(c));
	if (c->p < c->end && *c->p == '.')
	{
		c->p++;
		start = c->p;
		while (c->p < c->end && *c->p >= '0' && *c->p <= '9')
			c->p++;
		if (c->p == start)
			return (json_fail(c));
	}
	if (c->p < c->end && (*c->p == 'e' || *c->p == 'E'))
	{
		c->p++;
		if (c->p < c->end && (*c->p == '+' || *c->p == '-'))
			c->p++;
		start = c->p;
		while (c->p < c->end && *c->p >= '0' && *c->p <= '9')
			c->p++;
		if (c->p == start)
			return (json_fail(c));
	}
	return (1);
}

int beehive_json_skip_value (struct json_cur *c)
{
	char	ch;

	if (c->err)
		return (0);
	ch = json_peek(c);
	switch (ch)
	{
		case '{':
		{
			if (!beehive_json_object_begin(c))
				return (0);
			/* Keys can be any length, so skip them as plain string values
			   instead of reading them into a buffer. */
			for (;;)
			{
				if (!json_member(c, '}'))
					return (!c->err);
				if (!beehive_json_skip_value(c))	/* key: a string */
					return (0);
				if (json_peek(c) != ':')
					return (json_fail(c));
				c->p++;
				if (!beehive_json_skip_value(c))
					return (0);
			}
		}
		case '[':
			if (!beehive_json_array_begin(c))
				return (0);
			while (beehive_json_array_next(c))
				if (!beehive_json_skip_value(c))
					return (0);
			return (!c->err);
		case '"':
			c->p++;
			while (c->p < c->end && *c->p != '"')
			{
				if ((unsigned char) *c->p < 0x20)
					return (json_fail(c));
				if (*c->p == '\\' && c->end - c->p < 2)
					return (json_fail(c));
				c->p += (*c->p == '\\') ? 2 : 1;
			}
			if (c->p >= c->end)
				return (json_fail(c));
			c->p++;
			return (1);
		case 't': return (json_literal(c, "true"));
		case 'f': return (json_literal(c, "false"));
		case 'n': return (json_literal(c, "null"));
		default:
			if (ch == '-' || (ch >= '0' && ch <= '9'))
				return (json_skip_number(c));
			return (json_fail(c));
	}
}

int beehive_json_at_end (struct json_cur *c)
{
	return (!c->err && json_peek(c) == 0 && c->p == c->end);
}
