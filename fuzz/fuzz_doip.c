/*
 * libFuzzer target: DoIP over TCP and UDP, as qnx-diag receives it. Includes src/main.c as is
 * (its main() renamed) and feeds the input through a real socket pair, so handle_tcp() and
 * handle_udp() read it with recv()/recvfrom() exactly as on QNX, then hand diagnostic messages
 * to the real UDS code.
 *
 * Input: first byte bit 0 selects UDP (one datagram) or TCP (a byte stream, any framing).
 */
#define main diag_main
#include "../src/main.c"
#undef main

#include <fcntl.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static bool init;
	if (!init) {
		signal(SIGPIPE, SIG_IGN);
		cfg.n_services = 1;
		snprintf(cfg.services[0].name, sizeof cfg.services[0].name, "brake_monitor");
		cfg.services[0].dtc = 0x9A0011;
		cfg.services[0].pid = 4242;
		init = true;
	}
	if (size < 1)
		return 0;
	bool udp = data[0] & 1;
	data++, size--;
	int sv[2];
	if (socketpair(AF_UNIX, udp ? SOCK_DGRAM : SOCK_STREAM, 0, sv) == -1)
		return 0;
	fcntl(sv[0], F_SETFL, O_NONBLOCK); /* replies never block the harness */
	if (udp) {
		if (size > 0 && write(sv[1], data, size) == (ssize_t)size)
			handle_udp(sv[0]);
		close(sv[0]);
	} else {
		memset(&clients[0], 0, sizeof clients[0]);
		clients[0].fd = sv[0];
		if (size > 0 && write(sv[1], data, size) != (ssize_t)size) {
			close(sv[0]);
			close(sv[1]);
			return 0;
		}
		shutdown(sv[1], SHUT_WR); /* end of stream after the input */
		while (clients[0].fd > 0)
			handle_tcp(&clients[0]); /* closes sv[0] at end of stream or on error */
	}
	close(sv[1]);
	return 0;
}
