/*
 * QNX-specific system layer: live data for ReadDataByIdentifier and supervision of the ECU's
 * critical processes, whose termination sets a DTC.
 */
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/procmgr.h>
#include <sys/stat.h>
#include <sys/syspage.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "diag.h"

extern char **environ;

static int chid = -1, coid = -1;
static uint64_t idle_prev, wall_prev;
static uint8_t cpu_load;

void logf_(const char *fmt, ...)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	printf("[%6.2f] ", ts.tv_sec + ts.tv_nsec / 1e9);
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* procnto's first threads, one per CPU, are the idle threads: their running time is idle time. */
static uint64_t idle_ns(void)
{
	int fd = open("/proc/1/as", O_RDONLY);
	if (fd < 0)
		return 0;
	uint64_t sum = 0;
	for (int tid = 1; tid <= _syspage_ptr->num_cpu; tid++) {
		procfs_status st;
		memset(&st, 0, sizeof st);
		st.tid = tid;
		if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL) == EOK && st.tid == tid)
			sum += st.sutime;
	}
	close(fd);
	return sum;
}

void qnx_sys_init(void)
{
	idle_prev = idle_ns();
	wall_prev = now_ns();
}

void qnx_sys_tick(void)
{
	uint64_t idle = idle_ns(), wall = now_ns();
	uint64_t span = (wall - wall_prev) * _syspage_ptr->num_cpu;
	if (span > 0 && idle >= idle_prev) {
		uint64_t busy = span > idle - idle_prev ? span - (idle - idle_prev) : 0;
		cpu_load = (uint8_t)(busy * 100 / span);
	}
	idle_prev = idle;
	wall_prev = wall;
}

uint8_t qnx_cpu_load_pct(void) { return cpu_load; }

uint32_t qnx_uptime_s(void) { return (uint32_t)(now_ns() / 1000000000ull); }

/* On QNX, the size reported for /proc is the amount of free system memory. */
uint32_t qnx_free_mem_mib(void)
{
	struct stat st;
	return stat("/proc", &st) == 0 ? (uint32_t)(st.st_size >> 20) : 0;
}

uint16_t qnx_process_count(void)
{
	DIR *d = opendir("/proc");
	uint16_t n = 0;
	if (!d)
		return 0;
	for (struct dirent *e; (e = readdir(d));)
		if (e->d_name[0] >= '1' && e->d_name[0] <= '9')
			n++;
	closedir(d);
	return n;
}

void qnx_os_release(char *buf, size_t len)
{
	struct utsname u;
	if (uname(&u) == 0)
		snprintf(buf, len, "%s %s", u.sysname, u.release);
	else
		snprintf(buf, len, "QNX");
}

/* ---- supervision ---------------------------------------------------------------------------- */

pthread_mutex_t diag_lock = PTHREAD_MUTEX_INITIALIZER;
static void (*death_cb)(uint64_t);

uint64_t qnx_now_ns(void) { return now_ns(); }

/* Blocked on procnto's pulse: runs as soon as any process terminates. */
static void *monitor_thread(void *arg)
{
	(void)arg;
	for (;;) {
		struct _pulse p;
		if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1)
			continue;
		uint64_t t = now_ns();
		pthread_mutex_lock(&diag_lock);
		death_cb(t);
		pthread_mutex_unlock(&diag_lock);
	}
	return NULL;
}

int qnx_monitor_start(void (*on_death)(uint64_t), int priority)
{
	death_cb = on_death;
	if ((chid = ChannelCreate(_NTO_CHF_PRIVATE)) == -1)
		return -1;
	if ((coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0)) == -1)
		return -1;
	struct sigevent ev;
	SIGEV_PULSE_INIT(&ev, coid, priority, _PULSE_CODE_MINAVAIL, 0);
	/* QNX 8 delivers only registered events; procnto is reached through SYSMGR_COID. */
	SIGEV_MAKE_UPDATEABLE(&ev);
	if (MsgRegisterEvent(&ev, SYSMGR_COID) == -1)
		return -1;
	if (procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH, &ev) == -1)
		return -1;
	pthread_attr_t a;
	struct sched_param sp = {.sched_priority = priority};
	pthread_attr_init(&a);
	pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&a, SCHED_FIFO);
	pthread_attr_setschedparam(&a, &sp);
	pthread_t tid;
	return pthread_create(&tid, &a, monitor_thread, NULL) == 0 ? 0 : -1;
}

int qnx_service_start(int i)
{
	service_t *s = &cfg.services[i];
	char cmd[160];
	snprintf(cmd, sizeof cmd, "exec %s", s->cmd);
	char *argv[] = {"sh", "-c", cmd, NULL};
	pid_t pid;
	if (posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ) != 0)
		return -1;
	s->pid = pid;
	return pid;
}

bool qnx_service_alive(int i)
{
	service_t *s = &cfg.services[i];
	if (s->pid <= 0)
		return false;
	int status;
	pid_t r = waitpid(s->pid, &status, WNOHANG); /* reaps it if it was our child */
	if (r == s->pid || (r == -1 && errno == ECHILD && kill(s->pid, 0) == -1)) {
		s->pid = 0;
		return false;
	}
	return true;
}
