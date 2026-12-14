/* Beehive support for Snes9x. Copyright (c) 2026 Sean B. Moore.
   Released under the same licence as Snes9x (see LICENSE). */
/***********************************************************************************
  Read-only memory mapping of a .hive (see beehive_map.h).

  Kept apart from beehive.c so the platform headers (windows.h in particular)
  stay out of everything else.
 ***********************************************************************************/

#include <string.h>

#include "beehive_map.h"

#if defined(_WIN32) && !defined(_XBOX)
#include <windows.h>
#if !defined(WINAPI_FAMILY_PARTITION) || WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#define BEEHIVE_MAP_WIN32
#include <stdlib.h>
#include <encodings/utf.h>
#endif
#elif defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || \
      defined(__NetBSD__) || defined(__OpenBSD__) || defined(__HAIKU__)
#define BEEHIVE_MAP_POSIX
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

int beehive_map_open (struct beehive_map *m, const char *path)
{
	memset(m, 0, sizeof(*m));
	if (!path)
		return (0);

#if defined(BEEHIVE_MAP_POSIX)
	{
		struct stat	 st;
		void		*p;
		int		 fd = open(path, O_RDONLY);

		if (fd < 0)
			return (0);
		if (fstat(fd, &st) != 0 || st.st_size <= 0 ||
		    (unsigned long long) st.st_size > (size_t) -1)
		{
			close(fd);
			return (0);
		}
		p = mmap(NULL, (size_t) st.st_size, PROT_READ, MAP_SHARED, fd, 0);
		close(fd);	/* the mapping keeps the file */
		if (p == MAP_FAILED)
			return (0);
		m->base = (const uint8_t *) p;
		m->size = (size_t) st.st_size;
		return (1);
	}
#elif defined(BEEHIVE_MAP_WIN32)
	{
		wchar_t		*wpath = utf8_to_utf16_string_alloc(path);
		HANDLE		 file, mapping;
		LARGE_INTEGER	 size;
		void		*p = NULL;

		if (!wpath)
			return (0);
		file = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL,
		                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		free(wpath);
		if (file == INVALID_HANDLE_VALUE)
			return (0);
		if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
		    (unsigned long long) size.QuadPart > (size_t) -1)
		{
			CloseHandle(file);
			return (0);
		}
		mapping = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
		if (mapping)
		{
			p = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
			CloseHandle(mapping);	/* the view keeps the mapping */
		}
		CloseHandle(file);
		if (!p)
			return (0);
		m->base = (const uint8_t *) p;
		m->size = (size_t) size.QuadPart;
		return (1);
	}
#else
	return (0);
#endif
}

void beehive_map_close (struct beehive_map *m)
{
	if (!m->base)
		return;
#if defined(BEEHIVE_MAP_POSIX)
	munmap((void *) m->base, m->size);
#elif defined(BEEHIVE_MAP_WIN32)
	UnmapViewOfFile(m->base);
#endif
	memset(m, 0, sizeof(*m));
}
