/* XGB35 hardware smoke test: require four concurrent pinned CPU workers. */
#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int work(int cpu, int start)
{
	cpu_set_t mask;
	struct timespec begin, now;
	uint32_t sum = 0;
	unsigned long blocks = 0;
	char byte;
	CPU_ZERO(&mask);
	CPU_SET(cpu, &mask);
	if (sched_setaffinity(0, sizeof(mask), &mask) || read(start, &byte, 1) != 0)
		return 1;
	clock_gettime(CLOCK_MONOTONIC, &begin);
	do {
		unsigned i;
		for (i = 0; i < 65536; i++)
			sum = sum * 1664525u + 1013904223u;
		blocks++;
		if (sched_getcpu() != cpu)
			return 1;
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while ((now.tv_sec - begin.tv_sec) * 1000000000LL +
		 now.tv_nsec - begin.tv_nsec < 2000000000LL);
	printf("CPU%d blocks=%lu checksum=%08x start_us=%lld end_us=%lld\n", cpu, blocks, sum,
	       (long long)begin.tv_sec * 1000000 + begin.tv_nsec / 1000,
	       (long long)now.tv_sec * 1000000 + now.tv_nsec / 1000);
	fflush(stdout);
	return 0;
}

int main(int argc, char **argv)
{
	int pipes[2], launched = 0, status, failures = 0;
	int cores = 4;
	if (argc == 2 && !strcmp(argv[1], "--online"))
		cores = sysconf(_SC_NPROCESSORS_ONLN);
	else if (argc != 1)
		return 1;
	if (cores < 2 || cores > 4)
		return 1;
	if (pipe(pipes)) return 1;
	for (int cpu = 0; cpu < cores; cpu++) {
		pid_t child = fork();
		if (child < 0) break;
		if (!child) {
			close(pipes[1]);
			_exit(work(cpu, pipes[0]));
		}
		launched++;
	}
	close(pipes[0]);
	close(pipes[1]);
	for (int i = 0; i < launched; i++)
		if (wait(&status) < 0 || !WIFEXITED(status) || WEXITSTATUS(status))
			failures++;
	return launched != cores || failures;
}
