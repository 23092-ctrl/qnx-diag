/* A stand-in for a critical service: a 10 ms periodic task at a real-time priority. */
#include <pthread.h>
#include <sched.h>
#include <time.h>

int main(void)
{
	struct sched_param sp = {.sched_priority = 30};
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
		/* ... read sensors, check limits ... */
	}
}
