/*
 * faultinject: sends a signal to a process by name and prints when, on CLOCK_MONOTONIC, so the
 * time to the DTC that qnx-diag logs can be measured on the same clock.
 *
 *   faultinject <process-name> [signal]      (default SIGSEGV)
 */
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: faultinject <process-name> [signal]\n");
		return 2;
	}
	int sig = argc > 2 ? atoi(argv[2]) : SIGSEGV;
	DIR *d = opendir("/proc");
	for (struct dirent *e; d && (e = readdir(d));) {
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
		exe[strcspn(exe, "\n")] = '\0';
		const char *base = strrchr(exe, '/');
		if (strcmp(base ? base + 1 : exe, argv[1]))
			continue;
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		kill(atoi(e->d_name), sig);
		printf("signal %d sent to %s (pid %s) at t=%llu ns\n", sig, argv[1], e->d_name,
		       (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec);
		return 0;
	}
	fprintf(stderr, "%s: not running\n", argv[1]);
	return 1;
}
