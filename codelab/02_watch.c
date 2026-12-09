/*
 * Step 2: watch processes by name and say which one ended, the moment it ends.
 *   02_watch [-p priority] name...
 * The death pulse says only that *some* process ended; this checks the watched ones.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/procmgr.h>

#define MAX 8
static struct { const char *name; pid_t pid; } watch[MAX];
static int nwatch;

static unsigned long long now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* The pid of a running process whose executable is called `name`, or 0. */
static pid_t find(const char *name)
{
	DIR *d = opendir("/proc");
	pid_t found = 0;
	for (struct dirent *e; d && !found && (e = readdir(d));) {
		char path[64], exe[256];
		snprintf(path, sizeof path, "/proc/%s/exefile", e->d_name);
		int fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		ssize_t n = read(fd, exe, sizeof exe - 1);
		close(fd);
		if (n <= 0)
			continue;
		exe[n] = '\0';
		const char *base = strrchr(exe, '/');
		if (strcmp(base ? base + 1 : exe, name) == 0 && atoi(e->d_name) != getpid())
			found = atoi(e->d_name);
	}
	if (d)
		closedir(d);
	return found;
}

/* Alive, and not a zombie: a process that ended but whose parent has not collected its exit
 * status yet still has a pid, and kill(pid, 0) still succeeds on it. */
static int alive(pid_t pid)
{
	char path[64];
	snprintf(path, sizeof path, "/proc/%d/as", pid);
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	procfs_info info;
	int ok = devctl(fd, DCMD_PROC_INFO, &info, sizeof info, NULL) == EOK && !(info.flags & _NTO_PF_ZOMBIE);
	close(fd);
	return ok;
}

int main(int argc, char **argv)
{
	int prio = 40, opt;
	while ((opt = getopt(argc, argv, "p:")) != -1)
		prio = atoi(optarg);
	for (int i = optind; i < argc && nwatch < MAX; i++)
		watch[nwatch++].name = argv[i];
	if (!nwatch) {
		fprintf(stderr, "usage: 02_watch [-p priority] name...\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Real-time priority: the check must not wait behind the rest of the system. */
	struct sched_param sp = {.sched_priority = prio};
	pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

	int chid = ChannelCreate(_NTO_CHF_PRIVATE);
	int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
	struct sigevent ev;
	SIGEV_PULSE_INIT(&ev, coid, prio, 1, 0);
	SIGEV_MAKE_UPDATEABLE(&ev);
	if (MsgRegisterEvent(&ev, SYSMGR_COID) == -1 ||
	    procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH, &ev) == -1) {
		perror("death notification");
		return 1;
	}
	for (int i = 0; i < nwatch; i++) {
		watch[i].pid = find(watch[i].name);
		printf("watching %s: %s\n", watch[i].name, watch[i].pid ? "running" : "not running yet");
	}

	for (;;) {
		struct _pulse p;
		if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1)
			continue;
		unsigned long long t = now_ns();
		for (int i = 0; i < nwatch; i++) {
			if (watch[i].pid && !alive(watch[i].pid)) {
				printf("%s (pid %d) ended: detected at t=%llu ns\n", watch[i].name, watch[i].pid, t);
				watch[i].pid = 0;
			} else if (!watch[i].pid && (watch[i].pid = find(watch[i].name))) {
				printf("%s is running again (pid %d)\n", watch[i].name, watch[i].pid);
			}
		}
	}
}
