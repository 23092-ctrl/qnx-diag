/*
 * libFuzzer target: sequences of UDS requests, so the fuzzer also reaches the session, security
 * and DTC states. Input: records [len][len bytes]; len 0 makes the supervised service die
 * (DTC set), len 255 runs a tick (session timeout, pending reset).
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"

extern bool fuzz_service_up;
config_t cfg = {.vin = "QNXDIAGDEMO000001", .logical_address = 0x1001};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static bool init;
	if (!init) {
		cfg.n_services = 1;
		snprintf(cfg.services[0].name, sizeof cfg.services[0].name, "brake_monitor");
		cfg.services[0].dtc = 0x9A0011;
		cfg.services[0].pid = 4242;
		init = true;
	}
	uint8_t resp[4092];
	size_t i = 0;
	while (i < size) {
		uint8_t len = data[i++];
		if (len == 0) {
			fuzz_service_up = false;
			uds_service_failed(0);
			continue;
		}
		if (len == 255) {
			uds_tick();
			continue;
		}
		if (len == 254) {
			uint8_t seed_req[] = {0x27, 0x01}, key[6] = {0x27, 0x02};
			if (uds_handle(seed_req, 2, resp, sizeof resp) == 6 && resp[0] == 0x67) {
				uint32_t seed = (uint32_t)resp[2] << 24 | (uint32_t)resp[3] << 16 |
						(uint32_t)resp[4] << 8 | resp[5];
				uint32_t k = uds_key_for_seed(seed);
				key[2] = k >> 24; key[3] = k >> 16; key[4] = k >> 8; key[5] = (uint8_t)k;
				uds_handle(key, 6, resp, sizeof resp);
			}
			continue;
		}
		if (len > size - i)
			len = (uint8_t)(size - i);
		size_t n = uds_handle(data + i, len, resp, sizeof resp);
		if (n > sizeof resp)
			__builtin_trap(); /* a response may never exceed the buffer */
		i += len;
	}
	return 0;
}
