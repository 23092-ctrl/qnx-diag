/*
 * Step 1: ask the process manager for a pulse whenever any process on the system ends.
 *   01_death        register the event first (the QNX 8 way)
 *   01_death -n     skip MsgRegisterEvent(), to see what happens
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>

int main(int argc, char **argv)
{
	int do_register = !(argc > 1 && strcmp(argv[1], "-n") == 0);
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* A channel to receive on, and a connection to it that the process manager will use. */
	int chid = ChannelCreate(_NTO_CHF_PRIVATE);
	int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
	struct sigevent ev;
	SIGEV_PULSE_INIT(&ev, coid, 10, 1, 0);

	/* QNX 8: an event must be registered for the server that will deliver it. The process
	 * manager is reached through the special connection SYSMGR_COID. */
	if (do_register) {
		SIGEV_MAKE_UPDATEABLE(&ev);
		if (MsgRegisterEvent(&ev, SYSMGR_COID) == -1) {
			perror("MsgRegisterEvent");
			return 1;
		}
	}
	if (procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH, &ev) == -1) {
		perror("procmgr_event_notify_add");
		return 1;
	}
	printf("waiting for processes to end%s\n", do_register ? "" : " (event NOT registered)");

	for (int n = 1;; n++) {
		struct _pulse p;
		if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1)
			return perror("MsgReceivePulse"), 1;
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		printf("[%9.3f s] pulse %d: a process ended\n", ts.tv_sec + ts.tv_nsec / 1e9, n);
	}
}
