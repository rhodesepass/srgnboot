/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include <limits.h>

size_t strlen(const char *s)
{
	const char *end = s;
	while (*end)
		++end;
	return end - s;
}

size_t strnlen(const char *s, size_t n)
{
	size_t i = 0;
	while (i < n && s[i])
		++i;
	return i;
}

char *strchr(const char *s, int c)
{
	while (*s && (unsigned char)*s != (unsigned char)c)
		++s;
	return (unsigned char)*s == (unsigned char)c ? (char *)s : NULL;
}

int strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		++a;
		++b;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

/* libfdt overlay fixups encode property offsets as unsigned decimal strings. */
unsigned long strtoul(const char *s, char **end, int base)
{
	unsigned long result = 0;
	if (base == 10)
		while (*s >= '0' && *s <= '9') {
			unsigned digit = *s++ - '0';
			result = result > (ULONG_MAX - digit) / 10 ?
				 ULONG_MAX : result * 10 + digit;
		}
	if (end)
		*end = (char *)s;
	return result;
}

void *memmove(void *dest, const void *src, size_t n)
{
	unsigned char *d = dest;
	const unsigned char *s = src;
	if ((uintptr_t)d <= (uintptr_t)s)
		for (size_t i = 0; i < n; ++i)
			d[i] = s[i];
	else
		while (n) {
			--n;
			d[n] = s[n];
		}
	return dest;
}

void *memchr(const void *s, int c, size_t n)
{
	const unsigned char *p = s;
	for (size_t i = 0; i < n; ++i)
		if (p[i] == (unsigned char)c)
			return (void *)(p + i);
	return NULL;
}

int memcmp(const void *left, const void *right, size_t n)
{
	const unsigned char *a = left, *b = right;
	for (size_t i = 0; i < n; ++i)
		if (a[i] != b[i])
			return a[i] - b[i];
	return 0;
}

char *strrchr(const char *s, int c)
{
	const char *found = NULL;
	do {
		if ((unsigned char)*s == (unsigned char)c)
			found = s;
	} while (*s++);
	return (char *)found;
}
