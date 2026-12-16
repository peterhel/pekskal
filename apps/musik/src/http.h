/*
 * HTTP GET via curl multi i appens egen loop (ingen tråd): mu_http_fds ger det som ska pollas,
 * mu_http_run driver överföringarna och lämnar färdiga svar till done.
 */
#ifndef MU_HTTP_H
#define MU_HTTP_H

#include <poll.h>
#include <stddef.h>

typedef void (*mu_http_done)(void *data, unsigned tag, const char *body, size_t len, const char *err);

struct mu_http;

struct mu_http *mu_http_new(mu_http_done done, void *data);
void mu_http_free(struct mu_http *h);
/* Starta en hämtning. hdr = ett extra huvud ("Namn: värde") eller NULL. */
int mu_http_get(struct mu_http *h, unsigned tag, const char *url, const char *hdr);
/* Fyll högst max pollfd; antal. *timeout_ms = curl:s nästa tidsgräns (-1 = ingen). */
int mu_http_fds(struct mu_http *h, struct pollfd *fds, int max, int *timeout_ms);
void mu_http_run(struct mu_http *h);

#endif
