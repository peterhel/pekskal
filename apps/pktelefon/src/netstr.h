/*
 * Netstrings (baresips ctrl_tcp ramar in varje JSON-meddelande så): "LÄNGD:DATA,". Avkodaren tar
 * emot byte i den takt de kommer från socketen och lämnar ut ett helt meddelande i taget.
 */
#ifndef PT_NETSTR_H
#define PT_NETSTR_H

#include <stddef.h>

/* Längre meddelanden än så tas som ett trasigt flöde. */
#define PT_NS_MAX 65536

struct pt_ns {
	char *buf;
	size_t len, cap;
	size_t used; /* förbrukat av det senaste meddelandet; tas bort vid nästa feed/next */
};

/* "n:s," (malloc). NULL vid slut på minne. */
char *pt_ns_encode(const char *s, size_t n, size_t *out_len);

/* Lägg till n byte. -1 vid slut på minne. */
int pt_ns_feed(struct pt_ns *d, const char *data, size_t n);
/*
 * Nästa hela meddelande: 1 och *msg (giltig till nästa anrop, nollavslutad) och *n; 0 om det inte
 * kommit helt än; -1 om flödet är trasigt (då ska förbindelsen stängas).
 */
int pt_ns_next(struct pt_ns *d, const char **msg, size_t *n);
void pt_ns_reset(struct pt_ns *d);
void pt_ns_free(struct pt_ns *d);

#endif
