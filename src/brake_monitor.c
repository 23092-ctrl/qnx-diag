/*
 * Stand-in for a critical ECU service, supervised by qnx-diag: a 10 ms periodic task at a
 * real-time priority. Killing it (slay -s SEGV brake_monitor) is how the demo injects a fault.
 */
#include <pthread.h>
#include <sched.h>
#include <time.h>

int main(void)
{
	struct sched_param sp = {.sched_priority = 40};
	pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
	struct timespec next;
	clock_gettime(CLOCK_MONOTONIC, &next);
	for (;;) {
		next.tv_nsec += 10000000;
		if (next.tv_nsec >= 1000000000) {
			next.tv_nsec -= 1000000000;
			next.tv_sec++;
		}
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
		/* ... read wheel speeds, check brake pressure ... */
	}
}
