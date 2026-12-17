#include "wifi.h"

#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <stdarg.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define MS 1000ULL

static const char *const step_name[] = { "-", "anslut", "radio", "modul", "vila" };
static const char *const look_name[] = { "ok", "varning", "återansluter", "nere" };

static void set_err(struct pk_wifi *w, uint64_t now_us, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(w->err, sizeof(w->err), fmt, ap);
	va_end(ap);
	w->err_at = now_us;
}

void pk_wifi_init(struct pk_wifi *w, const struct pk_wifi_ops *ops, void *data, FILE *log, const char *iface,
		  uint64_t now_us)
{
	memset(w, 0, sizeof(*w));
	w->ops = ops;
	w->data = data;
	w->log = log;
	if (!iface)
		iface = PK_WIFI_IFACE;
	snprintf(w->iface, sizeof(w->iface), "%s", iface);
	w->sysnet = PK_WIFI_SYSNET;
	w->wireless = PK_WIFI_WIRELESS;
	snprintf(w->cmd[0], sizeof(w->cmd[0]), PK_WIFI_CONNECT "%s", iface);
	snprintf(w->cmd[1], sizeof(w->cmd[1]), PK_WIFI_RADIO PK_WIFI_CONNECT "%s", iface);
	snprintf(w->cmd[2], sizeof(w->cmd[2]), PK_WIFI_MODULE PK_WIFI_CONNECT "%s", iface);
	w->poll_ms = PK_WIFI_POLL_MS;
	w->fast_ms = PK_WIFI_FAST_MS;
	w->dead_ms = PK_WIFI_DEAD_MS;
	w->step_ms = PK_WIFI_STEP_MS;
	w->retry_ms = PK_WIFI_RETRY_MS;
	w->resume_ms = PK_WIFI_RESUME_MS;
	/* Anståndet vid start: som om gatewayen svarat så att den dör först efter START_MS. */
	w->ok_at = now_us + (PK_WIFI_START_MS - PK_WIFI_DEAD_MS) * MS;
	w->next_probe = now_us;
}

/* När nästa steg ska tas om gatewayen inte svarar innan dess. */
static uint64_t action_at(const struct pk_wifi *w)
{
	switch (w->step) {
	case PK_WIFI_OK: return w->ok_at + w->dead_ms * MS;
	case PK_WIFI_REST: return w->step_at + w->retry_ms * MS;
	default: return w->step_at + w->step_ms * MS;
	}
}

uint64_t pk_wifi_deadline(const struct pk_wifi *w)
{
	uint64_t d = w->next_probe;
	if (!w->child && action_at(w) < d)
		d = action_at(w);
	return d;
}

/* Steg w->step i ett barn. */
static void run_step(struct pk_wifi *w, uint64_t now_us)
{
	const char *cmd = w->cmd[w->step - PK_WIFI_STEP_CONNECT];
	pid_t pid = w->ops && w->ops->run ? w->ops->run(w->data, cmd) : -1;
	if (pid < 0) {
		if (w->log)
			fprintf(w->log, "pekskal: wifi: steg %d gick inte att starta\n", w->step);
		set_err(w, now_us, "steg %s gick inte att starta", step_name[w->step]);
	}
	w->child = pid > 0 ? pid : 0;
}

static void take_step(struct pk_wifi *w, uint64_t now_us)
{
	uint64_t since = w->lost_at && now_us > w->lost_at ? (now_us - w->lost_at) / 1000000 : 0;
	if (w->step == PK_WIFI_STEP_MODULE) {
		if (w->log)
			fprintf(w->log, "pekskal: wifi: gatewayen svarar inte efter modulen heller (%llu s); nytt försök "
					"om %llu s\n", (unsigned long long)since, (unsigned long long)(w->retry_ms / 1000));
		set_err(w, now_us, "inget svar efter modulen heller");
		w->step = PK_WIFI_REST;
		w->step_at = now_us;
		return;
	}
	if (w->step == PK_WIFI_OK)
		w->losses++;
	w->step = w->step == PK_WIFI_OK || w->step == PK_WIFI_REST ? PK_WIFI_STEP_CONNECT : w->step + 1;
	w->step_at = now_us;
	w->fixes++;
	if (w->log)
		fprintf(w->log, "pekskal: wifi: gatewayen har inte svarat på %llu s (skärmen %s): steg %d: %s\n",
			(unsigned long long)since, w->off ? "av" : "på", w->step, w->cmd[w->step - PK_WIFI_STEP_CONNECT]);
	run_step(w, now_us);
}

int pk_wifi_manual(struct pk_wifi *w, enum pk_wifi_step step, uint64_t now_us)
{
	if (w->child || step < PK_WIFI_STEP_CONNECT || step > PK_WIFI_STEP_MODULE)
		return -1;
	w->step = step;
	w->step_at = now_us;
	w->fixes++;
	if (w->log)
		fprintf(w->log, "pekskal: wifi: för hand: steg %d: %s\n", step, w->cmd[step - PK_WIFI_STEP_CONNECT]);
	run_step(w, now_us);
	return w->child ? 0 : -1;
}

static void probe(struct pk_wifi *w, uint64_t now_us)
{
	bool was = w->waiting;
	if (was && !w->lost_at) {
		w->lost_at = now_us;
		if (w->log)
			fprintf(w->log, "pekskal: wifi: gatewayen svarar inte (skärmen %s)\n", w->off ? "av" : "på");
		set_err(w, now_us, "gatewayen svarade inte");
	}
	if ((!w->ops || !w->ops->probe || w->ops->probe(w->data)) && !was) {
		if (w->log)
			fprintf(w->log, "pekskal: wifi: inget eko till gatewayen (ingen rutt?)\n");
		set_err(w, now_us, "ingen rutt till gatewayen");
	}
	w->waiting = true;
	bool fast = (was || now_us < w->fast_until) && w->step != PK_WIFI_REST;
	w->next_probe = now_us + (fast ? w->fast_ms : w->poll_ms) * MS;
}

void pk_wifi_tick(struct pk_wifi *w, uint64_t now_us)
{
	if (!w->child && now_us >= action_at(w))
		take_step(w, now_us);
	if (now_us >= w->next_probe)
		probe(w, now_us);
}

void pk_wifi_answer(struct pk_wifi *w, uint64_t now_us)
{
	if ((w->lost_at || w->step != PK_WIFI_OK) && w->log)
		fprintf(w->log, "pekskal: wifi: gatewayen svarar igen efter %llu s (steg: %s)\n",
			(unsigned long long)(w->lost_at && now_us > w->lost_at ? (now_us - w->lost_at) / 1000000 : 0),
			step_name[w->step]);
	w->ok_at = now_us;
	w->waiting = false;
	w->lost_at = 0;
	w->step = PK_WIFI_OK;
	w->fast_until = 0;
	w->next_probe = now_us + w->poll_ms * MS;
}

void pk_wifi_resumed(struct pk_wifi *w, uint64_t now_us)
{
	if (w->log)
		fprintf(w->log, "pekskal: wifi: vaknade, gatewayen ska svara inom %llu s\n",
			(unsigned long long)(w->resume_ms / 1000));
	/* Som om gatewayen svarat så att den dör efter resume_ms. */
	uint64_t back = (w->dead_ms - w->resume_ms) * MS;
	w->ok_at = now_us > back ? now_us - back : 0;
	w->step = PK_WIFI_OK;
	w->waiting = false;
	w->lost_at = 0;
	w->fast_until = now_us + w->resume_ms * MS;
	w->next_probe = now_us;
}

bool pk_wifi_child(struct pk_wifi *w, pid_t pid, int status, uint64_t now_us)
{
	if (!w->child || pid != w->child)
		return false;
	w->child = 0;
	if (WIFEXITED(status) && WEXITSTATUS(status))
		set_err(w, now_us, "steg %s: status %d", step_name[w->step], WEXITSTATUS(status));
	else if (!WIFEXITED(status))
		set_err(w, now_us, "steg %s dog", step_name[w->step]);
	if (w->log) {
		if (WIFEXITED(status))
			fprintf(w->log, "pekskal: wifi: steg %s klart (status %d)\n", step_name[w->step], WEXITSTATUS(status));
		else
			fprintf(w->log, "pekskal: wifi: steg %s dog (signal %d)\n", step_name[w->step],
				WIFSIGNALED(status) ? WTERMSIG(status) : 0);
	}
	return true;
}

void pk_wifi_refresh(struct pk_wifi *w)
{
	w->present = !pk_wifi_link(w->sysnet, w->iface, &w->up);
	w->signal = w->present ? pk_wifi_signal(w->wireless, w->iface) : 0;
}

enum pk_wifi_look pk_wifi_look(const struct pk_wifi *w)
{
	if (!w->present || !w->up)
		return PK_WIFI_LOOK_DOWN;
	if (w->child || (w->step != PK_WIFI_OK && w->step != PK_WIFI_REST))
		return PK_WIFI_LOOK_FIXING;
	if (w->watching && (w->lost_at || w->step == PK_WIFI_REST))
		return PK_WIFI_LOOK_WARN;
	return PK_WIFI_LOOK_OK;
}

static unsigned long long secs(uint64_t now_us, uint64_t then_us)
{
	return now_us > then_us ? (now_us - then_us) / 1000000 : 0;
}

void pk_wifi_describe(const struct pk_wifi *w, uint64_t now_us, char *out, size_t size)
{
	char ok[32], addr[INET_ADDRSTRLEN], sig[16], err[PK_WIFI_ERR_MAX + 32];
	if (w->ok_at > now_us || !w->ok_at)
		snprintf(ok, sizeof(ok), "-");
	else
		snprintf(ok, sizeof(ok), "för %llu s sedan", secs(now_us, w->ok_at));
	if (pk_wifi_addr(w->iface, addr, sizeof(addr)))
		snprintf(addr, sizeof(addr), "ingen");
	if (w->signal)
		snprintf(sig, sizeof(sig), "%d dBm", w->signal);
	else
		snprintf(sig, sizeof(sig), "-");
	if (*w->err)
		snprintf(err, sizeof(err), "för %llu s sedan: %s", secs(now_us, w->err_at), w->err);
	else
		snprintf(err, sizeof(err), "-");
	snprintf(out, size, "svar=%s steg=%s tapp=%d steg=%d läge=%s adress=%s signal=%s fel=%s", ok,
		 step_name[w->step], w->losses, w->fixes, look_name[pk_wifi_look(w)], addr, sig, err);
}

/* 'N s', 'N min' eller 'N h'. */
static void ago(char *out, size_t size, unsigned long long s)
{
	if (s < 60)
		snprintf(out, size, "%llu s", s);
	else if (s < 3600)
		snprintf(out, size, "%llu min", s / 60);
	else
		snprintf(out, size, "%llu h", s / 3600);
}

void pk_wifi_menu_text(const struct pk_wifi *w, uint64_t now_us, char *out, size_t size)
{
	char state[64], addr[INET_ADDRSTRLEN], when[24];
	switch (pk_wifi_look(w)) {
	case PK_WIFI_LOOK_OK: snprintf(state, sizeof(state), w->watching ? "Ansluten, gatewayen svarar" : "Uppe (ingen vakt)"); break;
	case PK_WIFI_LOOK_WARN: snprintf(state, sizeof(state), "Inget eko från gatewayen"); break;
	case PK_WIFI_LOOK_FIXING: snprintf(state, sizeof(state), "Återansluter: %s", step_name[w->step]); break;
	case PK_WIFI_LOOK_DOWN: snprintf(state, sizeof(state), w->present ? "%s är avstängt" : "Inget %s", w->iface); break;
	}
	if (pk_wifi_addr(w->iface, addr, sizeof(addr)))
		snprintf(addr, sizeof(addr), "ingen adress");
	size_t n = (size_t)snprintf(out, size, "%s\nAdress: %s\n", state, addr);
	if (w->signal && n < size)
		n += (size_t)snprintf(out + n, size - n, "Signal: %d dBm\n", w->signal);
	if (n >= size)
		return;
	if (*w->err) {
		ago(when, sizeof(when), secs(now_us, w->err_at));
		snprintf(out + n, size - n, "Senaste fel: %s\nför %s sedan", w->err, when);
	} else {
		snprintf(out + n, size - n, "Inga fel");
	}
}

int pk_wifi_addr(const char *iface, char *out, size_t size)
{
	struct ifreq r = { 0 };
	if (strlen(iface) >= sizeof(r.ifr_name))
		return -1;
	strcpy(r.ifr_name, iface);
	r.ifr_addr.sa_family = AF_INET;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	int ret = ioctl(fd, SIOCGIFADDR, &r);
	close(fd);
	if (ret)
		return -1;
	return inet_ntop(AF_INET, &((struct sockaddr_in *)&r.ifr_addr)->sin_addr, out, (socklen_t)size) ? 0 : -1;
}

int pk_wifi_link(const char *sysnet, const char *iface, bool *up)
{
	char path[128];
	*up = false;
	if (!*iface || snprintf(path, sizeof(path), "%s/%s/flags", sysnet, iface) >= (int)sizeof(path))
		return -1;
	FILE *f = fopen(path, "re");
	if (!f)
		return -1;
	unsigned flags = 0;
	if (fscanf(f, "%x", &flags) == 1)
		*up = flags & IFF_UP;
	fclose(f);
	return 0;
}

int pk_wifi_signal(const char *wireless, const char *iface)
{
	FILE *f = fopen(wireless, "re");
	if (!f)
		return 0;
	char line[256], name[32];
	unsigned status;
	double link, level;
	int dbm = 0;
	while (fgets(line, sizeof(line), f))
		/* ' wlan0: 0000   56.  -54.  -256 …': status, länkkvalitet, nivå (dBm), brus. */
		if (sscanf(line, " %31[^:]: %x %lf %lf", name, &status, &link, &level) == 4 && !strcmp(name, iface) &&
		    level < 0)
			dbm = (int)level;
	fclose(f);
	return dbm;
}

int pk_wifi_gateway(const char *route, const char *iface, struct in_addr *gw)
{
	FILE *f = fopen(route, "re");
	if (!f)
		return -1;
	char line[256], name[32];
	unsigned dst, via, flags;
	int ret = -1;
	while (ret && fgets(line, sizeof(line), f))
		/* Iface Destination Gateway Flags …, adresserna hex i nätverksordning. */
		if (sscanf(line, "%31s %x %x %x", name, &dst, &via, &flags) == 4 && !strcmp(name, iface) && !dst &&
		    (flags & 3) == 3 /* RTF_UP | RTF_GATEWAY */) {
			gw->s_addr = via;
			ret = 0;
		}
	fclose(f);
	return ret;
}

int pk_wifi_ping_open(FILE *log)
{
	/* Ping-socketen (net.ipv4.ping_group_range) behöver inget; den råa CAP_NET_RAW. */
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
	if (fd < 0)
		fd = socket(AF_INET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
	if (fd < 0 && log)
		fprintf(log, "pekskal: wifi: ICMP-socket: %s\n", strerror(errno));
	return fd;
}

static uint16_t checksum(const void *p, size_t n)
{
	const uint8_t *b = p;
	uint32_t sum = 0;
	for (size_t i = 0; i + 1 < n; i += 2)
		sum += (uint32_t)(b[i] | b[i + 1] << 8);
	if (n & 1)
		sum += b[n - 1];
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return (uint16_t)~sum;
}

/* Den råa socketen får allt ICMP: våra svar känns igen på id. Ping-socketen sätter sitt eget. */
static uint16_t ping_id(void)
{
	return htons((uint16_t)getpid());
}

int pk_wifi_ping_send(int fd, struct in_addr gw, uint16_t seq)
{
	struct icmphdr h = { .type = ICMP_ECHO };
	h.un.echo.id = ping_id();
	h.un.echo.sequence = htons(seq);
	h.checksum = checksum(&h, sizeof(h));
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr = gw };
	return sendto(fd, &h, sizeof(h), MSG_DONTWAIT, (struct sockaddr *)&to, sizeof(to)) == sizeof(h) ? 0 : -1;
}

int pk_wifi_ping_read(int fd)
{
	int type = 0, n = 0;
	socklen_t len = sizeof(type);
	getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len);
	uint8_t buf[512];
	for (ssize_t r; (r = recv(fd, buf, sizeof(buf), MSG_DONTWAIT)) > 0;) {
		size_t off = 0;
		if (type == SOCK_RAW) {
			off = (size_t)(buf[0] & 0xf) * 4; /* IP-huvudet först */
			if ((size_t)r < off + sizeof(struct icmphdr))
				continue;
		} else if ((size_t)r < sizeof(struct icmphdr)) {
			continue;
		}
		struct icmphdr h;
		memcpy(&h, buf + off, sizeof(h));
		if (h.type == ICMP_ECHOREPLY && (type != SOCK_RAW || h.un.echo.id == ping_id()))
			n++;
	}
	return n;
}
