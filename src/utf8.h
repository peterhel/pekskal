/* UTF-8 läses tecken för tecken av både fonten och Wayland-tangentbordet. */
#ifndef PK_UTF8_H
#define PK_UTF8_H

#include <stdint.h>

/* Läs ett tecken och flytta *sp. 0 vid slut; ogiltiga byte blir U+FFFD. */
static inline uint32_t pk_utf8_next(const char **sp)
{
	const unsigned char *s = (const unsigned char *)*sp;
	if (!*s)
		return 0;
	int n = *s < 0x80 ? 0 : (*s & 0xe0) == 0xc0 ? 1 : (*s & 0xf0) == 0xe0 ? 2 : (*s & 0xf8) == 0xf0 ? 3 : -1;
	if (n < 0) {
		(*sp)++;
		return 0xfffd;
	}
	uint32_t cp = n ? *s & (0x3f >> n) : *s;
	for (int i = 1; i <= n; i++) {
		if ((s[i] & 0xc0) != 0x80) {
			*sp += i;
			return 0xfffd;
		}
		cp = cp << 6 | (s[i] & 0x3f);
	}
	*sp += n + 1;
	return cp;
}

#endif
