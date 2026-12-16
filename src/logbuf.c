#include "logbuf.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

void pk_logbuf_init(struct pk_logbuf *b, int fd, pk_log_write fn)
{
	b->fd = fd;
	b->write = fn ? fn : write;
	b->len = 0;
	b->dropped = 0;
	b->last = 0;
}

static ssize_t cookie_write(void *c, const char *s, size_t n)
{
	pk_logbuf_add(c, s, n);
	return n;
}

FILE *pk_logbuf_file(struct pk_logbuf *b)
{
	FILE *f = fopencookie(b, "w", (cookie_io_functions_t){ .write = cookie_write });
	if (f)
		setvbuf(f, NULL, _IONBF, 0);
	return f;
}

static unsigned lines(const char *s, size_t n)
{
	unsigned k = 0;
	for (size_t i = 0; i < n; i++)
		k += s[i] == '\n';
	return k + (n && s[n - 1] != '\n');
}

/* Släng hela rader framifrån tills minst need (1..len) byte är fria. */
static void drop(struct pk_logbuf *b, size_t need)
{
	size_t cut = need;
	while (cut < b->len && b->buf[cut - 1] != '\n')
		cut++;
	b->dropped += lines(b->buf, cut); /* allt slängt: även en halv rad sist */
	memmove(b->buf, b->buf + cut, b->len - cut);
	b->len -= cut;
}

void pk_logbuf_add(struct pk_logbuf *b, const char *s, size_t n)
{
	if (n > sizeof(b->buf)) {
		/* Bara slutet ryms: allt gammalt och början av det nya slängs och räknas. */
		size_t skip = n - sizeof(b->buf);
		b->dropped += lines(b->buf, b->len) + lines(s, skip);
		b->len = 0;
		s += skip;
		n = sizeof(b->buf);
	}
	if (b->len + n > sizeof(b->buf))
		drop(b, b->len + n - sizeof(b->buf));
	memcpy(b->buf + b->len, s, n);
	b->len += n;
}

int64_t pk_logbuf_wait(const struct pk_logbuf *b, uint64_t now_us, uint64_t last_input_us)
{
	if (!b->len && !b->dropped)
		return -1;
	uint64_t at = b->last ? b->last + PK_LOGBUF_PERIOD_US : 0;
	if (last_input_us && last_input_us + PK_LOGBUF_QUIET_US > at)
		at = last_input_us + PK_LOGBUF_QUIET_US;
	return now_us >= at ? 0 : (int64_t)(at - now_us);
}

/* Skriv så mycket som går; EINTR försöks igen. Antal skrivna byte, errno satt om det blev färre. */
static size_t put(struct pk_logbuf *b, const char *s, size_t n)
{
	size_t done = 0;
	while (done < n) {
		ssize_t w = b->write(b->fd, s + done, n - done);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			if (w == 0)
				errno = EIO;
			break;
		}
		done += (size_t)w;
	}
	return done;
}


/*
 * EAGAIN: det som inte kom ut ligger kvar till nästa gång. Andra fel: resten slängs och räknas,
 * så att nästa skrivning säger hur många rader som gick förlorade.
 */
void pk_logbuf_flush(struct pk_logbuf *b, uint64_t now_us)
{
	if (!b->len && !b->dropped)
		return;
	b->last = now_us;
	if (b->dropped) {
		char head[64];
		size_t n = (size_t)snprintf(head, sizeof(head),
					    "logg: %u rader slängda (full buffert eller skrivfel)\n", b->dropped);
		size_t w = put(b, head, n);
		if (w == 0 && errno == EAGAIN)
			return;
		b->dropped = 0;
		if (w < n && errno == EAGAIN)
			return; /* halv rubrik ute; raderna försöks nästa gång */
	}
	size_t w = put(b, b->buf, b->len);
	if (w < b->len && errno == EAGAIN) {
		memmove(b->buf, b->buf + w, b->len - w);
		b->len -= w;
		return;
	}
	if (w < b->len)
		b->dropped += lines(b->buf + w, b->len - w);
	b->len = 0;
}
