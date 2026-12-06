// nivalo-virtual-init: runs a virtual device's program and starts it again when the board restarts
// (README, "Virtual board"). It is mechanism, not a boundary: it runs in the same sandbox as the sketch.
//
//   nivalo-virtual-init <program>
//
// NIVALO_VIRTUAL_STATE_FILE must name the store's file: a restart keeps the store, so without one the first
// restart would lose the device's state. The first start gets NIVALO_VIRTUAL_FIRST_START=1, every later one 0:
// the program seeds a fresh store only on the first start, and a restart that finds its store gone ends the run
// instead of starting over.
//
// A restart is any end of the program except NIVALO_VIRTUAL_EXIT_STATE_LOST (4) and a failed exec (127): a
// requested restart (exit 3: ESP.restart(), a watchdog, an overdue handler; the program reports those itself),
// a crash or a signal, or another exit. For those last ones the next start gets NIVALO_VIRTUAL_RESTART_CAUSE,
// which it reports on the board channel. After 5 restarts within 60 s init gives up and exits 3 ("kept
// restarting"); on a lost store it exits 4.
//
// SIGTERM or SIGINT stops the run: init passes the signal on, and once the program has ended it exits with
// 128 + the signal, never starting it again. A stop that arrives between two starts is never lost: init checks
// for it right before each start.
//
// The run's serial budget (8 MiB with one marker, NivaloVirtualBoard.h) spans restarts: init creates it in
// shared memory and passes it on as NIVALO_VIRTUAL_RUN_FD.
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define EXIT_RESTART 3
#define EXIT_STATE_LOST 4
#define RESTARTS_ALLOWED 5
#define RESTART_WINDOW_S 60

static volatile sig_atomic_t stopSignal = 0;

static void onStop(int signal) { stopSignal = signal; }
static void onChild(int signal) { (void)signal; }

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

// Lets any pending stop signal run its handler, then blocks the signals again.
static void takePendingSignals(const sigset_t *original, const sigset_t *blocked)
{
    sigprocmask(SIG_SETMASK, original, NULL);
    sigprocmask(SIG_BLOCK, blocked, NULL);
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr, "usage: nivalo-virtual-init <program>\n");
        return 2;
    }
    const char *state = getenv("NIVALO_VIRTUAL_STATE_FILE");
    if (state == NULL || state[0] == '\0')
    {
        fprintf(stderr, "nivalo-virtual-init: NIVALO_VIRTUAL_STATE_FILE isn't set; a restart would lose the "
                        "device's state\n");
        return 2;
    }

    // The run's serial budget, shared by every start of the program. Without it each start counts on its own.
    const int budget = memfd_create("nivalo-virtual-run", 0);
    if (budget >= 0 && ftruncate(budget, 4096) == 0)
    {
        char value[16];
        snprintf(value, sizeof(value), "%d", budget);
        setenv("NIVALO_VIRTUAL_RUN_FD", value, 1);
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = onStop;
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    action.sa_handler = onChild;
    sigaction(SIGCHLD, &action, NULL);
    sigset_t blocked, original, waiting;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGTERM);
    sigaddset(&blocked, SIGINT);
    sigaddset(&blocked, SIGCHLD);
    sigprocmask(SIG_BLOCK, &blocked, &original);
    // What sigsuspend waits with: the original mask, so the three signals can arrive.
    waiting = original;
    sigdelset(&waiting, SIGTERM);
    sigdelset(&waiting, SIGINT);
    sigdelset(&waiting, SIGCHLD);

    double starts[RESTARTS_ALLOWED + 1];
    int count = 0;
    char cause[96] = "";
    for (int first = 1;; first = 0)
    {
        takePendingSignals(&original, &blocked);
        if (stopSignal != 0) return 128 + stopSignal;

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

        const pid_t child = fork();
        if (child < 0)
        {
            perror("nivalo-virtual-init: fork");
            return 1;
        }
        if (child == 0)
        {
            signal(SIGTERM, SIG_DFL);
            signal(SIGINT, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            sigprocmask(SIG_SETMASK, &original, NULL);
            // A crash ends the program by its signal; no core file is written anywhere.
            const struct rlimit noCore = {0, 0};
            setrlimit(RLIMIT_CORE, &noCore);
            setenv("NIVALO_VIRTUAL_FIRST_START", first ? "1" : "0", 1);
            if (cause[0] != '\0') setenv("NIVALO_VIRTUAL_RESTART_CAUSE", cause, 1);
            else unsetenv("NIVALO_VIRTUAL_RESTART_CAUSE");
            char *const childArgv[] = {argv[1], NULL};
            execv(argv[1], childArgv);
            perror("nivalo-virtual-init: exec");
            _exit(127);
        }

        int status = 0;
        int forwarded = 0;
        for (;;)
        {
            const pid_t reaped = waitpid(child, &status, WNOHANG);
            if (reaped == child) break;
            if (reaped < 0 && errno != EINTR)
            {
                perror("nivalo-virtual-init: wait");
                return 1;
            }
            if (stopSignal != 0 && !forwarded)
            {
                kill(child, stopSignal);
                forwarded = 1;
                continue;
            }
            sigsuspend(&waiting);
        }
        if (stopSignal != 0) return 128 + stopSignal;
        if (WIFEXITED(status) && WEXITSTATUS(status) == EXIT_STATE_LOST) return EXIT_STATE_LOST;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 127) return 127;
        // Any other end is a board restart. The program reported a requested one itself.
        if (WIFSIGNALED(status))
        {
            snprintf(cause, sizeof(cause), "the program crashed (signal %d)", WTERMSIG(status));
        }
        else if (WIFEXITED(status) && WEXITSTATUS(status) != EXIT_RESTART)
        {
            snprintf(cause, sizeof(cause), "the program exited (status %d)", WEXITSTATUS(status));
        }
        else
        {
            cause[0] = '\0';
        }
    }
}
