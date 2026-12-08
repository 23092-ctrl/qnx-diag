/*
 * Host stand-ins for the QNX system layer (src/qnx_sys.c), so the protocol code (src/uds.c and
 * the DoIP code in src/main.c) can be fuzzed on Linux with sanitizers. Only the functions that
 * read QNX state are replaced; the parsers under test are the real ones.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "diag.h"

pthread_mutex_t diag_lock = PTHREAD_MUTEX_INITIALIZER;
bool fuzz_service_up = true;
int fuzz_reboots;

void logf_(const char *fmt, ...) { (void)fmt; }
void qnx_sys_init(void) {}
void qnx_sys_tick(void) {}
uint32_t qnx_uptime_s(void) { return 123; }
uint32_t qnx_free_mem_mib(void) { return 512; }
uint16_t qnx_process_count(void) { return 20; }
uint8_t qnx_cpu_load_pct(void) { return 7; }
void qnx_os_release(char *buf, size_t len) { snprintf(buf, len, "QNX 8.0.0"); }
uint64_t qnx_now_ns(void) { return 1; }
int qnx_monitor_start(void (*cb)(uint64_t), int prio) { (void)cb; (void)prio; return 0; }
int qnx_service_start(int i) { cfg.services[i].pid = 4242; fuzz_service_up = true; return 4242; }
bool qnx_service_alive(int i) { (void)i; return fuzz_service_up; }
int sysmgr_reboot(void) { fuzz_reboots++; return 0; }
