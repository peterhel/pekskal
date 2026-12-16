#include "logbuf.h"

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

/* Släng hela rader framifrån tills minst need (1..len) byte är fria. */
static void drop(struct pk_logbuf *b, size_t need)
{
	size_t cut = need;
	while (cut < b->len && b->buf[cut - 1] != '\n')
		cut++;
	for (size_t i = 0; i < cut; i++)
		b->dropped += b->buf[i] == '\n';
	if (b->buf[cut - 1] != '\n')
		b->dropped++; /* allt slängt, även en halv rad sist */
	memmove(b->buf, b->buf + cut, b->len - cut);
	b->len -= cut;
}

void pk_logbuf_add(struct pk_logbuf *b, const char *s, size_t n)
{
	if (n > sizeof(b->buf)) {
		s += n - sizeof(b->buf);
		n = sizeof(b->buf);
	}
	if (b->len + n > sizeof(b->buf))
		drop(b, b->len + n - sizeof(b->buf));
	memcpy(b->buf + b->len, s, n);
	b->len += n;
}

int64_t pk_logbuf_wait(const struct pk_logbuf *b, uint64_t now_us)
{
	if (!b->len && !b->dropped)
		return -1;
	if (!b->last || now_us >= b->last + PK_LOGBUF_PERIOD_US)
		return 0;
	return (int64_t)(b->last + PK_LOGBUF_PERIOD_US - now_us);
}

static void put(struct pk_logbuf *b, const char *s, size_t n)
{
	while (n) {
		ssize_t w = b->write(b->fd, s, n);
		if (w <= 0)
			return; /* fel: raderna är borta, loopen ska inte vänta på dem */
		s += w;
		n -= (size_t)w;
	}
}

void pk_logbuf_flush(struct pk_logbuf *b, uint64_t now_us)
{
	if (!b->len && !b->dropped)
		return;
	if (b->dropped) {
		char head[64];
		int n = snprintf(head, sizeof(head), "logg: %u rader slängda, bufferten var full\n", b->dropped);
		put(b, head, (size_t)n);
	}
	put(b, b->buf, b->len);
	b->len = 0;
	b->dropped = 0;
	b->last = now_us;
}
