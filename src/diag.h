/*
 * qnx-diag: a UDS (ISO 14229-1) diagnostic server over DoIP (ISO 13400-2) for QNX 8.0 ECUs.
 * Shared definitions between the DoIP transport (main.c), the UDS services (uds.c) and the
 * QNX system layer (qnx_sys.c).
 */
#ifndef DIAG_H
#define DIAG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* ---- configuration ---------------------------------------------------------------------- */

#define MAX_SERVICES 8
#define MAX_DTCS 16
#define VIN_LEN 17

typedef struct {
	char name[32];       /* shown in logs and the routine result */
	char cmd[128];       /* command line used to (re)start it */
	uint32_t dtc;        /* 3-byte DTC set when the process terminates */
	pid_t pid;           /* 0 when not running */
	unsigned restarts;
} service_t;

typedef struct {
	char vin[VIN_LEN + 1];
	uint16_t logical_address; /* this ECU */
	uint8_t eid[6];
	uint8_t gid[6];
	bool allow_reboot;        /* ECUReset hardReset may reboot QNX */
	service_t services[MAX_SERVICES];
	int n_services;
} config_t;

extern config_t cfg;

/* ---- UDS ---------------------------------------------------------------------------------- */

/* Service identifiers. */
enum {
	SID_SESSION = 0x10, SID_RESET = 0x11, SID_CLEAR_DTC = 0x14, SID_READ_DTC = 0x19,
	SID_READ_DID = 0x22, SID_SECURITY = 0x27, SID_WRITE_DID = 0x2E, SID_ROUTINE = 0x31,
	SID_TESTER_PRESENT = 0x3E, SID_DTC_SETTING = 0x85,
};

/* Negative response codes. */
enum {
	NRC_SERVICE_NOT_SUPPORTED = 0x11, NRC_SUBFUNCTION_NOT_SUPPORTED = 0x12,
	NRC_INCORRECT_LENGTH = 0x13, NRC_CONDITIONS_NOT_CORRECT = 0x22, NRC_SEQUENCE_ERROR = 0x24,
	NRC_REQUEST_OUT_OF_RANGE = 0x31, NRC_SECURITY_ACCESS_DENIED = 0x33, NRC_INVALID_KEY = 0x35,
	NRC_EXCEEDED_ATTEMPTS = 0x36, NRC_DELAY_NOT_EXPIRED = 0x37,
	NRC_SERVICE_NOT_IN_SESSION = 0x7F,
};

/* Handles one UDS request; writes the response into resp and returns its length, or 0 if no
 * response is to be sent (suppressPosRspMsgIndicationBit). */
size_t uds_handle(const uint8_t *req, size_t len, uint8_t *resp, size_t cap);

/* Called about every 100 ms: session timeout (S3) and pending actions. */
void uds_tick(void);

/* A monitored process terminated (index into cfg.services). */
void uds_service_failed(int index);

/* The key the tester must send for a seed (demo algorithm, documented in the README). */
uint32_t uds_key_for_seed(uint32_t seed);

/* ---- QNX system layer --------------------------------------------------------------------- */

void qnx_sys_init(void);
uint32_t qnx_uptime_s(void);
uint32_t qnx_free_mem_mib(void);  /* stat("/proc").st_size: free memory on QNX */
uint16_t qnx_process_count(void);
uint8_t qnx_cpu_load_pct(void);   /* from the idle threads of procnto, sampled by qnx_sys_tick */
void qnx_os_release(char *buf, size_t len);
void qnx_sys_tick(void);          /* every second: CPU sample */

/* Service supervision. qnx_monitor_start() asks procnto for a pulse on every process death and
 * starts a thread, blocked on that pulse at a real-time priority, that calls on_death() at once
 * with diag_lock held. */
int qnx_monitor_start(void (*on_death)(uint64_t when_ns), int priority);

/* Serialises the UDS state between the network loop and the supervision thread. */
#include <pthread.h>
extern pthread_mutex_t diag_lock;
uint64_t qnx_now_ns(void);
int qnx_service_start(int index);   /* spawn; returns pid or -1 */
bool qnx_service_alive(int index);

void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
