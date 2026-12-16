#include "logbuf.h"

#include <errno.h>
#include <signal.h>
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

static struct pk_logbuf *crash_bufs[2];

/* Bara async-signal-safe: write, inget stdio. */
static void crash_put(int fd, const char *s, size_t n)
{
	while (n) {
		ssize_t w = write(fd, s, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return;
		s += w;
		n -= (size_t)w;
	}
}

static void on_crash(int sig)
{
	int e = errno;
	for (int i = 0; i < 2; i++) {
		struct pk_logbuf *b = crash_bufs[i];
		if (!b || b->fd < 0)
			continue;
		if (b->dropped) {
			static const char head[] = "logg: rader slängda före kraschen\n";
			crash_put(b->fd, head, sizeof(head) - 1);
		}
		crash_put(b->fd, b->buf, b->len);
		b->len = 0;
	}
	errno = e;
	/* SA_RESETHAND: standardhanteringen gäller igen och tar signalen när hanteraren återvänder. */
	raise(sig);
}

void pk_logbuf_on_crash(struct pk_logbuf *a, struct pk_logbuf *b)
{
	crash_bufs[0] = a;
	crash_bufs[1] = b;
	/* Egen stack: en SIGSEGV från en full stack ska också nå hanteraren. */
	static char alt[16384];
	stack_t st = { .ss_sp = alt, .ss_size = sizeof(alt) };
	sigaltstack(&st, NULL);
	struct sigaction sa = { .sa_handler = on_crash, .sa_flags = SA_RESETHAND | SA_ONSTACK };
	sigemptyset(&sa.sa_mask);
	static const int sigs[] = { SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL };
	for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
		sigaction(sigs[i], &sa, NULL);
}
