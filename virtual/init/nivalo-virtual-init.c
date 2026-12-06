// nivalo-virtual-init: runs a virtual device's program and starts it again when the board restarts
// (README, "Virtual board"). It is mechanism, not a boundary: it runs in the same sandbox as the sketch.
//
//   nivalo-virtual-init <program>
//
// The first start gets NIVALO_VIRTUAL_FIRST_START=1, every later one 0: the program seeds a fresh store
// only on the first start, and a restart that finds its store gone ends the run instead of starting over.
// A restart is any end of the program except NIVALO_VIRTUAL_EXIT_STATE_LOST: a requested restart (exit 3:
// ESP.restart(), a watchdog, an overdue handler), a crash or a signal, or a plain exit. After 5 restarts
// within 60 s it gives up and exits 3 itself ("kept restarting"); on a lost store it exits 4.
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define EXIT_RESTART 3
#define EXIT_STATE_LOST 4
#define RESTARTS_ALLOWED 5
#define RESTART_WINDOW_S 60

static pid_t child = -1;

// Signals for init (Docker's stop, the launcher's kill) end the program first.
static void forward(int signal)
{
    if (child > 0) kill(child, signal);
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr, "usage: nivalo-virtual-init <program>\n");
        return 2;
    }
    signal(SIGTERM, forward);
    signal(SIGINT, forward);
    double starts[RESTARTS_ALLOWED + 1];
    int count = 0;
    for (int first = 1;; first = 0)
    {
        const double started = now();
        // The starts within the window, this one included.
        int kept = 0;
        for (int i = 0; i < count; ++i)
        {
            if (started - starts[i] < RESTART_WINDOW_S) starts[kept++] = starts[i];
        }
        count = kept;
        if (count >= RESTARTS_ALLOWED)
        {
            fprintf(stderr, "nivalo-virtual-init: the board kept restarting (%d times within %d s); stopping\n",
                    RESTARTS_ALLOWED, RESTART_WINDOW_S);
            return EXIT_RESTART;
        }
        starts[count++] = started;

        child = fork();
        if (child < 0)
        {
            perror("nivalo-virtual-init: fork");
            return 1;
        }
        if (child == 0)
        {
            setenv("NIVALO_VIRTUAL_FIRST_START", first ? "1" : "0", 1);
            char *const childArgv[] = {argv[1], NULL};
            execv(argv[1], childArgv);
            perror("nivalo-virtual-init: exec");
            _exit(127);
        }
        int status = 0;
        while (waitpid(child, &status, 0) < 0)
        {
            if (errno != EINTR)
            {
                perror("nivalo-virtual-init: wait");
                return 1;
            }
        }
        child = -1;
        if (WIFEXITED(status) && WEXITSTATUS(status) == EXIT_STATE_LOST) return EXIT_STATE_LOST;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 127) return 127;
        // Any other end is a board restart.
    }
}
