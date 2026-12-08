/*
 * UDS (ISO 14229-1) services of the ECU: sessions, security access, data identifiers, DTCs,
 * reset, a self-test routine and DTC setting control.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmgr.h>
#include <time.h>
#include <unistd.h>

#include "diag.h"

#define SESSION_DEFAULT 0x01
#define SESSION_PROGRAMMING 0x02
#define SESSION_EXTENDED 0x03
#define S3_MS 5000            /* back to the default session without TesterPresent */
#define MAX_ATTEMPTS 3
#define LOCKOUT_MS 10000

/* DTC status bits (ISO 14229-1 D.2) this ECU reports. */
#define ST_TEST_FAILED 0x01
#define ST_FAILED_THIS_CYCLE 0x02
#define ST_PENDING 0x04
#define ST_CONFIRMED 0x08
#define ST_FAILED_SINCE_CLEAR 0x20
#define STATUS_AVAILABILITY (ST_TEST_FAILED | ST_FAILED_THIS_CYCLE | ST_PENDING | ST_CONFIRMED | \
			     ST_FAILED_SINCE_CLEAR)

#define DID_VIN 0xF190
#define DID_SW_VERSION 0xF189
#define DID_ECU_SERIAL 0xF18C
#define DID_REPAIR_SHOP 0xF198
#define DID_ACTIVE_SESSION 0xF186
#define DID_UPTIME 0x0100
#define DID_FREE_MEM 0x0101
#define DID_PROCESSES 0x0102
#define DID_CPU_LOAD 0x0103
#define DID_OS_RELEASE 0x0104
#define DID_SERVICES 0x0110
#define DID_RESTARTS 0x0111
#define RID_SELF_TEST 0x0201

static struct {
	uint32_t code;
	uint8_t status;
} dtcs[MAX_DTCS];
static int n_dtcs;

static uint8_t session = SESSION_DEFAULT;
static bool unlocked, seed_issued, dtc_setting_on = true;
static uint32_t seed;
static int failed_attempts;
static uint64_t last_request_ms, lockout_until_ms;
static char repair_shop[10] = "0000000000";
static int pending_reset; /* 0, 1 = hard (reboot), 3 = soft (restart services) */
static uint8_t self_test_result = 0xFF; /* 0xFF: never run */

static uint64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* Seeds must be unpredictable: read them from the kernel's random source. */
static uint32_t random_seed(void)
{
	uint32_t s = 0;
	FILE *f = fopen("/dev/urandom", "rb");
	if (f) {
		if (fread(&s, sizeof s, 1, f) != 1)
			s = 0;
		fclose(f);
	}
	return s ? s : (uint32_t)now_ms() * 2654435761u;
}

static size_t neg(uint8_t sid, uint8_t nrc, uint8_t *resp)
{
	resp[0] = 0x7F;
	resp[1] = sid;
	resp[2] = nrc;
	logf_("  -> negative response to 0x%02X: NRC 0x%02X", sid, nrc);
	return 3;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

/* Demo seed/key algorithm. A real ECU uses its OEM's secret algorithm or certificates (0x29). */
uint32_t uds_key_for_seed(uint32_t s)
{
	uint32_t x = s ^ 0x5A3C96E1u;
	return (x << 7) | (x >> 25);
}

static void set_dtc(uint32_t code)
{
	if (!dtc_setting_on) {
		logf_("  DTC 0x%06X not stored: DTC setting is off", code);
		return;
	}
	for (int i = 0; i < n_dtcs; i++)
		if (dtcs[i].code == code) {
			dtcs[i].status |= ST_TEST_FAILED | ST_FAILED_THIS_CYCLE | ST_PENDING | ST_CONFIRMED |
					  ST_FAILED_SINCE_CLEAR;
			return;
		}
	if (n_dtcs < MAX_DTCS) {
		dtcs[n_dtcs].code = code;
		dtcs[n_dtcs].status = ST_TEST_FAILED | ST_FAILED_THIS_CYCLE | ST_PENDING | ST_CONFIRMED |
				      ST_FAILED_SINCE_CLEAR;
		n_dtcs++;
	}
}

void uds_service_failed(int i)
{
	logf_("service %s (DTC 0x%06X) terminated", cfg.services[i].name, cfg.services[i].dtc);
	set_dtc(cfg.services[i].dtc);
}

/* A service that runs again keeps its DTC as confirmed, but the test no longer fails. */
static void service_recovered(int i)
{
	for (int k = 0; k < n_dtcs; k++)
		if (dtcs[k].code == cfg.services[i].dtc)
			dtcs[k].status &= (uint8_t)~ST_TEST_FAILED;
}

static void to_default_session(const char *why)
{
	if (session != SESSION_DEFAULT || unlocked)
		logf_("  session 0x%02X -> default (%s), security locked", session, why);
	session = SESSION_DEFAULT;
	unlocked = seed_issued = false;
	dtc_setting_on = true;
}

void uds_tick(void)
{
	if (session != SESSION_DEFAULT && now_ms() - last_request_ms > S3_MS)
		to_default_session("S3 timeout");
	if (pending_reset == 3) {
		pending_reset = 0;
		for (int i = 0; i < cfg.n_services; i++)
			if (!qnx_service_alive(i) && qnx_service_start(i) > 0) {
				cfg.services[i].restarts++;
				service_recovered(i);
				logf_("soft reset: restarted %s (pid %d)", cfg.services[i].name, cfg.services[i].pid);
			}
		to_default_session("ECU reset");
	} else if (pending_reset == 1) {
		logf_("hard reset: rebooting QNX");
		sysmgr_reboot();
	}
}

/* ---- services --------------------------------------------------------------------------------- */

static size_t session_control(const uint8_t *q, size_t n, uint8_t *r)
{
	if (n != 2)
		return neg(SID_SESSION, NRC_INCORRECT_LENGTH, r);
	uint8_t s = q[1] & 0x7F;
	if (s != SESSION_DEFAULT && s != SESSION_PROGRAMMING && s != SESSION_EXTENDED)
		return neg(SID_SESSION, NRC_SUBFUNCTION_NOT_SUPPORTED, r);
	if (s == SESSION_DEFAULT)
		to_default_session("requested");
	else {
		if (s != session)
			unlocked = seed_issued = false; /* a new session starts locked */
		session = s;
	}
	logf_("  session 0x%02X", session);
	r[0] = 0x50;
	r[1] = s;
	put16(r + 2, 50);   /* P2server_max: 50 ms */
	put16(r + 4, 500);  /* P2*server_max: 5000 ms, in units of 10 ms */
	return 6;
}

static size_t security_access(const uint8_t *q, size_t n, uint8_t *r)
{
	if (n < 2)
		return neg(SID_SECURITY, NRC_INCORRECT_LENGTH, r);
	if (session == SESSION_DEFAULT)
		return neg(SID_SECURITY, NRC_SERVICE_NOT_IN_SESSION, r);
	uint8_t sub = q[1] & 0x7F;
	if (sub == 0x01) { /* requestSeed */
		if (n != 2)
			return neg(SID_SECURITY, NRC_INCORRECT_LENGTH, r);
		if (now_ms() < lockout_until_ms)
			return neg(SID_SECURITY, NRC_DELAY_NOT_EXPIRED, r);
		r[0] = 0x67;
		r[1] = 0x01;
		if (unlocked) {
			put32(r + 2, 0); /* already unlocked: zero seed */
			return 6;
		}
		seed = random_seed();
		seed_issued = true;
		put32(r + 2, seed);
		logf_("  security: seed 0x%08X", seed);
		return 6;
	}
	if (sub == 0x02) { /* sendKey */
		if (n != 6)
			return neg(SID_SECURITY, NRC_INCORRECT_LENGTH, r);
		if (!seed_issued)
			return neg(SID_SECURITY, NRC_SEQUENCE_ERROR, r);
		uint32_t key = (uint32_t)q[2] << 24 | (uint32_t)q[3] << 16 | (uint32_t)q[4] << 8 | q[5];
		seed_issued = false;
		if (key != uds_key_for_seed(seed)) {
			if (++failed_attempts >= MAX_ATTEMPTS) {
				failed_attempts = 0;
				lockout_until_ms = now_ms() + LOCKOUT_MS;
				logf_("  security: %d wrong keys, locked out for %d s", MAX_ATTEMPTS, LOCKOUT_MS / 1000);
				return neg(SID_SECURITY, NRC_EXCEEDED_ATTEMPTS, r);
			}
			return neg(SID_SECURITY, NRC_INVALID_KEY, r);
		}
		failed_attempts = 0;
		unlocked = true;
		logf_("  security: unlocked");
		r[0] = 0x67;
		r[1] = 0x02;
		return 2;
	}
	return neg(SID_SECURITY, NRC_SUBFUNCTION_NOT_SUPPORTED, r);
}

/* Writes one DID's value at p; returns its length, or -1 if the DID is unknown. */
static int did_value(uint16_t did, uint8_t *p, size_t cap)
{
	char text[32];
	if (cap < 32)
		return -1;
	switch (did) {
	case DID_VIN: memcpy(p, cfg.vin, VIN_LEN); return VIN_LEN;
	case DID_SW_VERSION: memcpy(p, "qnx-diag 1.0", 12); return 12;
	case DID_ECU_SERIAL:
		memset(text, ' ', 8);
		gethostname(text, 9);
		for (int i = 0; i < 8; i++)
			p[i] = text[i] ? (uint8_t)text[i] : ' ';
		return 8;
	case DID_REPAIR_SHOP: memcpy(p, repair_shop, 10); return 10;
	case DID_ACTIVE_SESSION: p[0] = session; return 1;
	case DID_UPTIME: put32(p, qnx_uptime_s()); return 4;
	case DID_FREE_MEM: put32(p, qnx_free_mem_mib()); return 4;
	case DID_PROCESSES: put16(p, qnx_process_count()); return 2;
	case DID_CPU_LOAD: p[0] = qnx_cpu_load_pct(); return 1;
	case DID_OS_RELEASE:
		memset(text, 0, sizeof text);
		qnx_os_release(text, 17);
		for (int i = 0; i < 16; i++)
			p[i] = text[i] ? (uint8_t)text[i] : ' ';
		return 16;
	case DID_SERVICES: {
		uint8_t mask = 0;
		for (int i = 0; i < cfg.n_services; i++)
			if (qnx_service_alive(i))
				mask |= 1u << i;
		p[0] = mask;
		return 1;
	}
	case DID_RESTARTS: {
		unsigned total = 0;
		for (int i = 0; i < cfg.n_services; i++)
			total += cfg.services[i].restarts;
		put16(p, (uint16_t)total);
		return 2;
	}
	default: return -1;
	}
}

static size_t read_did(const uint8_t *q, size_t n, uint8_t *r, size_t cap)
{
	if (n < 3 || (n - 1) % 2)
		return neg(SID_READ_DID, NRC_INCORRECT_LENGTH, r);
	size_t out = 1;
	r[0] = 0x62;
	for (size_t i = 1; i + 1 < n; i += 2) {
		uint16_t did = (uint16_t)(q[i] << 8 | q[i + 1]);
		if (out + 2 + 32 > cap)
			return neg(SID_READ_DID, NRC_INCORRECT_LENGTH, r);
		put16(r + out, did);
		int len = did_value(did, r + out + 2, cap - out - 2);
		if (len < 0)
			return neg(SID_READ_DID, NRC_REQUEST_OUT_OF_RANGE, r);
		out += 2 + (size_t)len;
	}
	return out;
}

static size_t write_did(const uint8_t *q, size_t n, uint8_t *r)
{
	if (n < 4)
		return neg(SID_WRITE_DID, NRC_INCORRECT_LENGTH, r);
	uint16_t did = (uint16_t)(q[1] << 8 | q[2]);
	if (did != DID_REPAIR_SHOP)
		return neg(SID_WRITE_DID, NRC_REQUEST_OUT_OF_RANGE, r);
	if (session != SESSION_EXTENDED)
		return neg(SID_WRITE_DID, NRC_SERVICE_NOT_IN_SESSION, r);
	if (!unlocked)
		return neg(SID_WRITE_DID, NRC_SECURITY_ACCESS_DENIED, r);
	if (n != 3 + sizeof repair_shop)
		return neg(SID_WRITE_DID, NRC_INCORRECT_LENGTH, r);
	memcpy(repair_shop, q + 3, sizeof repair_shop);
	logf_("  repair shop code set to %.10s", repair_shop);
	r[0] = 0x6E;
	put16(r + 1, did);
	return 3;
}

static size_t read_dtc(const uint8_t *q, size_t n, uint8_t *r, size_t cap)
{
	if (n < 2)
		return neg(SID_READ_DTC, NRC_INCORRECT_LENGTH, r);
	uint8_t sub = q[1] & 0x7F, mask = n > 2 ? q[2] : 0xFF;
	if ((sub == 0x01 || sub == 0x02) && n != 3)
		return neg(SID_READ_DTC, NRC_INCORRECT_LENGTH, r);
	r[0] = 0x59;
	r[1] = sub;
	r[2] = STATUS_AVAILABILITY;
	if (sub == 0x01) { /* reportNumberOfDTCByStatusMask */
		uint16_t count = 0;
		for (int i = 0; i < n_dtcs; i++)
			count += (dtcs[i].status & mask) != 0;
		r[3] = 0x01; /* ISO 14229-1 DTC format */
		put16(r + 4, count);
		return 6;
	}
	if (sub == 0x02 || sub == 0x0A) { /* reportDTCByStatusMask, reportSupportedDTC */
		size_t out = 3;
		for (int i = 0; i < n_dtcs && out + 4 <= cap; i++) {
			if (sub == 0x02 && !(dtcs[i].status & mask))
				continue;
			r[out++] = (uint8_t)(dtcs[i].code >> 16);
			r[out++] = (uint8_t)(dtcs[i].code >> 8);
			r[out++] = (uint8_t)dtcs[i].code;
			r[out++] = dtcs[i].status;
		}
		return out;
	}
	return neg(SID_READ_DTC, NRC_SUBFUNCTION_NOT_SUPPORTED, r);
}

static size_t clear_dtc(const uint8_t *q, size_t n, uint8_t *r)
{
	if (n != 4)
		return neg(SID_CLEAR_DTC, NRC_INCORRECT_LENGTH, r);
	uint32_t group = (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
	if (group != 0xFFFFFF)
		return neg(SID_CLEAR_DTC, NRC_REQUEST_OUT_OF_RANGE, r);
	logf_("  %d DTC(s) cleared", n_dtcs);
	n_dtcs = 0;
	/* A fault that is still present is detected again at once. */
	for (int i = 0; i < cfg.n_services; i++)
		if (!qnx_service_alive(i))
			set_dtc(cfg.services[i].dtc);
	r[0] = 0x54;
	return 1;
}

static size_t ecu_reset(const uint8_t *q, size_t n, uint8_t *r)
{
	if (n != 2)
		return neg(SID_RESET, NRC_INCORRECT_LENGTH, r);
	uint8_t sub = q[1] & 0x7F;
	if (sub != 0x01 && sub != 0x03)
		return neg(SID_RESET, NRC_SUBFUNCTION_NOT_SUPPORTED, r);
	if (session == SESSION_DEFAULT)
		return neg(SID_RESET, NRC_SERVICE_NOT_IN_SESSION, r);
	if (!unlocked)
		return neg(SID_RESET, NRC_SECURITY_ACCESS_DENIED, r);
	if (sub == 0x01 && !cfg.allow_reboot)
		return neg(SID_RESET, NRC_CONDITIONS_NOT_CORRECT, r);
	pending_reset = sub; /* after the response has been sent */
	logf_("  ECU reset 0x%02X accepted", sub);
	r[0] = 0x51;
	r[1] = sub;
	return 2;
}

/* Self-test: every supervised service runs, enough free memory, and /tmp is writable. */
static uint8_t self_test(void)
{
	uint8_t result = 0;
	for (int i = 0; i < cfg.n_services; i++)
		if (!qnx_service_alive(i))
			result |= 0x01;
	if (qnx_free_mem_mib() < 32)
		result |= 0x02;
	FILE *f = fopen("/tmp/.qnx-diag-selftest", "w");
	if (!f || fputs("ok", f) < 0)
		result |= 0x04;
	if (f) {
		fclose(f);
		unlink("/tmp/.qnx-diag-selftest");
	}
	return result;
}

static size_t routine_control(const uint8_t *q, size_t n, uint8_t *r)
{
	if (n < 4)
		return neg(SID_ROUTINE, NRC_INCORRECT_LENGTH, r);
	uint8_t sub = q[1] & 0x7F;
	uint16_t rid = (uint16_t)(q[2] << 8 | q[3]);
	if (rid != RID_SELF_TEST)
		return neg(SID_ROUTINE, NRC_REQUEST_OUT_OF_RANGE, r);
	if (sub == 0x01) {
		self_test_result = self_test();
		logf_("  self-test: 0x%02X", self_test_result);
	} else if (sub == 0x03) {
		if (self_test_result == 0xFF)
			return neg(SID_ROUTINE, NRC_SEQUENCE_ERROR, r);
	} else
		return neg(SID_ROUTINE, NRC_SUBFUNCTION_NOT_SUPPORTED, r);
	r[0] = 0x71;
	r[1] = sub;
	put16(r + 2, rid);
	r[4] = self_test_result; /* 0 = passed; bits: services, memory, storage */
	return 5;
}

static size_t dtc_setting(const uint8_t *q, size_t n, uint8_t *r)
{
	if (n != 2)
		return neg(SID_DTC_SETTING, NRC_INCORRECT_LENGTH, r);
	uint8_t sub = q[1] & 0x7F;
	if (sub != 0x01 && sub != 0x02)
		return neg(SID_DTC_SETTING, NRC_SUBFUNCTION_NOT_SUPPORTED, r);
	if (session == SESSION_DEFAULT)
		return neg(SID_DTC_SETTING, NRC_SERVICE_NOT_IN_SESSION, r);
	dtc_setting_on = sub == 0x01;
	logf_("  DTC setting %s", dtc_setting_on ? "on" : "off");
	r[0] = 0xC5;
	r[1] = sub;
	return 2;
}

size_t uds_handle(const uint8_t *q, size_t n, uint8_t *r, size_t cap)
{
	if (n == 0)
		return 0;
	last_request_ms = now_ms();
	/* Bit 7 of the sub-function asks to suppress a positive response. */
	bool has_sub = q[0] == SID_SESSION || q[0] == SID_RESET || q[0] == SID_SECURITY ||
		       q[0] == SID_ROUTINE || q[0] == SID_TESTER_PRESENT || q[0] == SID_DTC_SETTING;
	bool suppress = has_sub && n >= 2 && (q[1] & 0x80);
	size_t len;
	switch (q[0]) {
	case SID_SESSION: len = session_control(q, n, r); break;
	case SID_RESET: len = ecu_reset(q, n, r); break;
	case SID_CLEAR_DTC: len = clear_dtc(q, n, r); break;
	case SID_READ_DTC: len = read_dtc(q, n, r, cap); break;
	case SID_READ_DID: len = read_did(q, n, r, cap); break;
	case SID_SECURITY: len = security_access(q, n, r); break;
	case SID_WRITE_DID: len = write_did(q, n, r); break;
	case SID_ROUTINE: len = routine_control(q, n, r); break;
	case SID_DTC_SETTING: len = dtc_setting(q, n, r); break;
	case SID_TESTER_PRESENT:
		if (n != 2 || (q[1] & 0x7F) != 0x00)
			len = neg(q[0], n != 2 ? NRC_INCORRECT_LENGTH : NRC_SUBFUNCTION_NOT_SUPPORTED, r);
		else {
			r[0] = 0x7E;
			r[1] = 0x00;
			len = 2;
		}
		break;
	default: len = neg(q[0], NRC_SERVICE_NOT_SUPPORTED, r); break;
	}
	if (suppress && len > 0 && r[0] != 0x7F)
		return 0;
	return len;
}
