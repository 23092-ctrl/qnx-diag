/*
 * qnx-diag: DoIP (ISO 13400-2) transport and main loop.
 *
 *   qnx-diag [-v VIN] [-a logical-address] [-R] [-s name:dtc:command]...
 *
 *   -v  vehicle identification number (17 characters)
 *   -a  this ECU's logical address (default 0x1001)
 *   -R  allow ECUReset hardReset (0x11 01) to reboot QNX
 *   -s  supervise a critical service: its DTC (hex) is set when it terminates, e.g.
 *       -s "brake-monitor:9A0011:/tmp/brake-monitor"
 *
 * UDP 13400: vehicle identification, entity status, diagnostic power mode.
 * TCP 13400: routing activation, diagnostic messages (UDS), alive check.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "diag.h"

#define DOIP_PORT 13400
#define MAX_CLIENTS 4
#define MAX_PAYLOAD 4096
#define HDR 8

/* Payload types. */
enum {
	PT_GENERIC_NACK = 0x0000, PT_VEHICLE_ID_REQ = 0x0001, PT_VEHICLE_ID_REQ_EID = 0x0002,
	PT_VEHICLE_ID_REQ_VIN = 0x0003, PT_VEHICLE_ANNOUNCE = 0x0004, PT_ROUTING_REQ = 0x0005,
	PT_ROUTING_RESP = 0x0006, PT_ALIVE_REQ = 0x0007, PT_ALIVE_RESP = 0x0008,
	PT_ENTITY_STATUS_REQ = 0x4001, PT_ENTITY_STATUS_RESP = 0x4002, PT_POWER_MODE_REQ = 0x4003,
	PT_POWER_MODE_RESP = 0x4004, PT_DIAG = 0x8001, PT_DIAG_ACK = 0x8002, PT_DIAG_NACK = 0x8003,
};

config_t cfg = {
	.vin = "QNXDIAG0000000001",
	.logical_address = 0x1001,
	.eid = {0x02, 0x00, 0x00, 0x00, 0x10, 0x01},
	.gid = {0x02, 0x00, 0x00, 0x00, 0x10, 0x00},
};

typedef struct {
	int fd;
	uint16_t tester;  /* 0 until routing is activated */
	uint8_t version;  /* protocol version the tester uses */
	uint8_t buf[HDR + MAX_PAYLOAD];
	size_t len;
} client_t;

static client_t clients[MAX_CLIENTS];

static size_t header(uint8_t *p, uint8_t version, uint16_t type, uint32_t len)
{
	p[0] = version;
	p[1] = (uint8_t)~version;
	p[2] = type >> 8;
	p[3] = (uint8_t)type;
	p[4] = len >> 24;
	p[5] = len >> 16;
	p[6] = len >> 8;
	p[7] = (uint8_t)len;
	return HDR;
}

static void send_all(int fd, const uint8_t *p, size_t n)
{
	while (n > 0) {
		ssize_t w = send(fd, p, n, 0);
		if (w <= 0)
			return;
		p += w;
		n -= (size_t)w;
	}
}

static size_t vehicle_announcement(uint8_t *out, uint8_t version)
{
	uint8_t *p = out + header(out, version, PT_VEHICLE_ANNOUNCE, 33);
	memcpy(p, cfg.vin, VIN_LEN);
	p[17] = cfg.logical_address >> 8;
	p[18] = (uint8_t)cfg.logical_address;
	memcpy(p + 19, cfg.eid, 6);
	memcpy(p + 25, cfg.gid, 6);
	p[31] = 0x00; /* further action: none */
	p[32] = 0x00; /* VIN/GID synchronised */
	return HDR + 33;
}

/* Validates a header; returns the payload type, or -1 with *nack set to the NACK code. */
static int check_header(const uint8_t *p, uint32_t *len, int *nack)
{
	if (p[0] + p[1] != 0xFF || (p[0] != 0x02 && p[0] != 0x03 && p[0] != 0xFF)) {
		*nack = 0x00; /* incorrect pattern format */
		return -1;
	}
	*len = (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
	if (*len > MAX_PAYLOAD) {
		*nack = 0x02; /* message too large */
		return -1;
	}
	return p[2] << 8 | p[3];
}

static void handle_udp(int fd)
{
	uint8_t in[HDR + 64], out[HDR + 64];
	struct sockaddr_in from;
	socklen_t fl = sizeof from;
	ssize_t n = recvfrom(fd, in, sizeof in, 0, (struct sockaddr *)&from, &fl);
	if (n < HDR)
		return;
	uint32_t len;
	int nack, type = check_header(in, &len, &nack);
	uint8_t version = in[0] == 0xFF ? 0x02 : in[0];
	size_t o = 0;
	if (type < 0) {
		o = header(out, 0x02, PT_GENERIC_NACK, 1);
		out[o++] = (uint8_t)nack;
	} else if (type == PT_VEHICLE_ID_REQ ||
		   (type == PT_VEHICLE_ID_REQ_EID && len == 6 && !memcmp(in + HDR, cfg.eid, 6)) ||
		   (type == PT_VEHICLE_ID_REQ_VIN && len == 17 && !memcmp(in + HDR, cfg.vin, 17))) {
		o = vehicle_announcement(out, version);
		logf_("UDP %s: vehicle identification", inet_ntoa(from.sin_addr));
	} else if (type == PT_ENTITY_STATUS_REQ) {
		int open = 0;
		for (int i = 0; i < MAX_CLIENTS; i++)
			open += clients[i].fd > 0;
		o = header(out, version, PT_ENTITY_STATUS_RESP, 7);
		out[o++] = 0x00; /* node type: DoIP gateway */
		out[o++] = MAX_CLIENTS;
		out[o++] = (uint8_t)open;
		out[o++] = 0; out[o++] = 0; out[o++] = MAX_PAYLOAD >> 8; out[o++] = MAX_PAYLOAD & 0xFF;
	} else if (type == PT_POWER_MODE_REQ) {
		o = header(out, version, PT_POWER_MODE_RESP, 1);
		out[o++] = 0x01; /* ready */
	} else
		return; /* EID/VIN not ours, or not a UDP request: stay silent */
	sendto(fd, out, o, 0, (struct sockaddr *)&from, fl);
}

static void close_client(client_t *c, const char *why)
{
	logf_("TCP tester 0x%04X disconnected (%s)", c->tester, why);
	close(c->fd);
	memset(c, 0, sizeof *c);
}

static void generic_nack(client_t *c, uint8_t code)
{
	uint8_t out[HDR + 1];
	size_t o = header(out, c->version ? c->version : 0x02, PT_GENERIC_NACK, 1);
	out[o++] = code;
	send_all(c->fd, out, o);
}

/*
 * ISO 13400-2: before refusing a source address that another socket holds, ask that socket
 * whether its tester is still there (alive check), and wait up to T_TCP_Alive_Check (500 ms).
 */
static bool alive_check(client_t *c)
{
	uint8_t out[HDR], in[HDR + 2];
	send_all(c->fd, out, header(out, c->version, PT_ALIVE_REQ, 0));
	struct pollfd pf = {.fd = c->fd, .events = POLLIN};
	size_t got = 0;
	while (poll(&pf, 1, 500) > 0) {
		ssize_t n = recv(c->fd, in + got, sizeof in - got, 0);
		if (n <= 0)
			return false;
		got += (size_t)n;
		if (got >= HDR + 2)
			return (in[2] << 8 | in[3]) == PT_ALIVE_RESP;
	}
	return false;
}

/* One complete DoIP message from a TCP tester. Returns false if the socket must be closed. */
static bool handle_tcp_message(client_t *c, uint16_t type, const uint8_t *p, uint32_t len)
{
	uint8_t out[HDR + MAX_PAYLOAD];
	size_t o;
	switch (type) {
	case PT_ROUTING_REQ: {
		if (len != 7 && len != 11) {
			generic_nack(c, 0x04); /* invalid payload length */
			return false;
		}
		uint16_t sa = (uint16_t)(p[0] << 8 | p[1]);
		uint8_t code = 0x10; /* routing successfully activated */
		if (p[2] != 0x00 && p[2] != 0x01)
			code = 0x06; /* unsupported activation type */
		for (int i = 0; i < MAX_CLIENTS; i++)
			if (&clients[i] != c && clients[i].fd > 0 && clients[i].tester == sa) {
				if (alive_check(&clients[i]))
					code = 0x03; /* source address already active on another socket */
				else
					close_client(&clients[i], "no answer to alive check");
			}
		o = header(out, c->version, PT_ROUTING_RESP, 9);
		out[o++] = sa >> 8; out[o++] = (uint8_t)sa;
		out[o++] = cfg.logical_address >> 8; out[o++] = (uint8_t)cfg.logical_address;
		out[o++] = code;
		memset(out + o, 0, 4);
		o += 4;
		send_all(c->fd, out, o);
		if (code != 0x10)
			return false;
		c->tester = sa;
		logf_("TCP routing activated for tester 0x%04X", sa);
		return true;
	}
	case PT_ALIVE_RESP:
		return true;
	case PT_DIAG: {
		if (len < 5) {
			generic_nack(c, 0x04);
			return false;
		}
		uint16_t sa = (uint16_t)(p[0] << 8 | p[1]), ta = (uint16_t)(p[2] << 8 | p[3]);
		uint8_t nack = 0;
		if (!c->tester || sa != c->tester)
			nack = 0x02; /* invalid source address */
		else if (ta != cfg.logical_address)
			nack = 0x03; /* unknown target address */
		/* Acknowledge (or refuse) the request first, as ISO 13400-2 requires. */
		o = header(out, c->version, nack ? PT_DIAG_NACK : PT_DIAG_ACK, 5);
		out[o++] = ta >> 8; out[o++] = (uint8_t)ta;
		out[o++] = sa >> 8; out[o++] = (uint8_t)sa;
		out[o++] = nack;
		send_all(c->fd, out, o);
		if (nack)
			return true;
		logf_("UDS request 0x%02X (%u bytes) from 0x%04X", p[4], len - 4, sa);
		uint8_t resp[MAX_PAYLOAD - 4];
		size_t rl = uds_handle(p + 4, len - 4, resp, sizeof resp);
		if (rl == 0)
			return true; /* positive response suppressed */
		o = header(out, c->version, PT_DIAG, (uint32_t)(4 + rl));
		out[o++] = cfg.logical_address >> 8; out[o++] = (uint8_t)cfg.logical_address;
		out[o++] = sa >> 8; out[o++] = (uint8_t)sa;
		memcpy(out + o, resp, rl);
		send_all(c->fd, out, o + rl);
		return true;
	}
	default:
		generic_nack(c, 0x01); /* unknown payload type */
		return true;
	}
}

static void handle_tcp(client_t *c)
{
	ssize_t n = recv(c->fd, c->buf + c->len, sizeof c->buf - c->len, 0);
	if (n <= 0) {
		close_client(c, n == 0 ? "closed" : strerror(errno));
		return;
	}
	c->len += (size_t)n;
	while (c->len >= HDR) {
		uint32_t len;
		int nack, type = check_header(c->buf, &len, &nack);
		if (type < 0) {
			generic_nack(c, (uint8_t)nack);
			close_client(c, "bad header");
			return;
		}
		if (c->len < HDR + len)
			return; /* wait for the rest */
		if (!c->version)
			c->version = c->buf[0];
		bool keep = handle_tcp_message(c, (uint16_t)type, c->buf + HDR, len);
		memmove(c->buf, c->buf + HDR + len, c->len - HDR - len);
		c->len -= HDR + len;
		if (!keep) {
			close_client(c, "refused");
			return;
		}
	}
}

static int listen_socket(int type)
{
	int fd = socket(AF_INET, type, 0), one = 1;
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(DOIP_PORT),
				.sin_addr.s_addr = htonl(INADDR_ANY)};
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	if (bind(fd, (struct sockaddr *)&a, sizeof a) == -1) {
		perror("bind");
		exit(1);
	}
	if (type == SOCK_STREAM)
		listen(fd, 4);
	return fd;
}

static void add_service(const char *spec)
{
	if (cfg.n_services == MAX_SERVICES)
		return;
	service_t *s = &cfg.services[cfg.n_services];
	char tmp[200];
	snprintf(tmp, sizeof tmp, "%s", spec);
	char *name = strtok(tmp, ":"), *dtc = strtok(NULL, ":"), *cmd = strtok(NULL, "");
	if (!name || !dtc || !cmd) {
		fprintf(stderr, "bad -s %s (want name:dtc:command)\n", spec);
		exit(2);
	}
	snprintf(s->name, sizeof s->name, "%s", name);
	snprintf(s->cmd, sizeof s->cmd, "%s", cmd);
	s->dtc = (uint32_t)strtoul(dtc, NULL, 16) & 0xFFFFFF;
	cfg.n_services++;
}

/* Supervision thread, diag_lock held: procnto says a process died; was it one of ours? */
static void on_process_death(uint64_t when_ns)
{
	for (int i = 0; i < cfg.n_services; i++)
		if (cfg.services[i].pid > 0 && !qnx_service_alive(i)) {
			uds_service_failed(i);
			logf_("  DTC 0x%06X set at t=%llu ns (%.1f us after procnto's notification)",
			      cfg.services[i].dtc, (unsigned long long)qnx_now_ns(), (qnx_now_ns() - when_ns) / 1e3);
		}
}

int main(int argc, char **argv)
{
	for (int c; (c = getopt(argc, argv, "v:a:Rs:")) != -1;) {
		if (c == 'v') snprintf(cfg.vin, sizeof cfg.vin, "%-17.17s", optarg);
		else if (c == 'a') cfg.logical_address = (uint16_t)strtoul(optarg, NULL, 0);
		else if (c == 'R') cfg.allow_reboot = true;
		else if (c == 's') add_service(optarg);
	}
	signal(SIGPIPE, SIG_IGN);
	qnx_sys_init();
	if (qnx_monitor_start(on_process_death, 50) == -1)
		perror("process death notification");
	for (int i = 0; i < cfg.n_services; i++) {
		if (qnx_service_start(i) > 0)
			logf_("supervising %s (pid %d), DTC 0x%06X", cfg.services[i].name,
			      cfg.services[i].pid, cfg.services[i].dtc);
		else
			logf_("could not start %s", cfg.services[i].name);
	}

	int udp = listen_socket(SOCK_DGRAM), tcp = listen_socket(SOCK_STREAM);
	logf_("qnx-diag: VIN %s, logical address 0x%04X, DoIP on UDP/TCP %d", cfg.vin,
	      cfg.logical_address, DOIP_PORT);

	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	time_t last_sec = t0.tv_sec;
	for (;;) {
		struct pollfd pf[2 + MAX_CLIENTS];
		int n = 0;
		pf[n++] = (struct pollfd){.fd = udp, .events = POLLIN};
		pf[n++] = (struct pollfd){.fd = tcp, .events = POLLIN};
		for (int i = 0; i < MAX_CLIENTS; i++)
			if (clients[i].fd > 0)
				pf[n++] = (struct pollfd){.fd = clients[i].fd, .events = POLLIN};
		poll(pf, (nfds_t)n, 100);

		if (pf[0].revents & POLLIN)
			handle_udp(udp);
		if (pf[1].revents & POLLIN) {
			int fd = accept(tcp, NULL, NULL), one = 1, slot = -1;
			for (int i = 0; i < MAX_CLIENTS && fd >= 0; i++)
				if (clients[i].fd <= 0) {
					slot = i;
					break;
				}
			if (slot < 0) {
				if (fd >= 0)
					close(fd); /* all sockets in use */
			} else {
				setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
				clients[slot].fd = fd;
				logf_("TCP connection accepted (socket %d)", slot);
			}
		}
		pthread_mutex_lock(&diag_lock);
		for (int k = 2; k < n; k++)
			if (pf[k].revents & (POLLIN | POLLHUP | POLLERR))
				for (int i = 0; i < MAX_CLIENTS; i++)
					if (clients[i].fd == pf[k].fd) {
						handle_tcp(&clients[i]);
						break;
					}
		pthread_mutex_unlock(&diag_lock);

		pthread_mutex_lock(&diag_lock);
		uds_tick();
		pthread_mutex_unlock(&diag_lock);
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		if (t.tv_sec != last_sec) {
			last_sec = t.tv_sec;
			qnx_sys_tick();
		}
	}
}
