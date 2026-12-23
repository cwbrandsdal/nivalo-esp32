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
// a crash or a signal, or another exit. Init reports those last ones on the board channel (an 'R' record on its
// own connection to NIVALO_VIRTUAL_BOARD_SOCKET, or stderr without one) before the next start, so they are
// reported even when the program never gets far enough to open the channel. After 5 restarts within 60 s init
// gives up, says so on the channel and exits 3 ("kept restarting"); on a lost store it exits 4.
//
// In check mode (NIVALO_VIRTUAL_CHECKS names a file, README "Checks") the program runs once: init ends with it, with
// its status (128 + the signal for a crash), and never starts it again. A clean end is the check's own and isn't
// reported; a crash or another end is, as above.
//
// SIGTERM or SIGINT stops the run: init passes the signal on, and once the program has ended it exits with
// 128 + the signal, never starting it again. Each start waits for init's release after the fork; a stop delivered
// before the release is written revokes it, so a stop that arrives before a start is never followed by one.
//
// The run's serial budget (8 MiB with one notice, NivaloVirtualBoard.h) spans restarts: init creates it in
// shared memory and passes it on as NIVALO_VIRTUAL_RUN_FD.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define EXIT_RESTART 3
#define EXIT_STATE_LOST 4
#define RESTARTS_ALLOWED 5
#define RESTART_WINDOW_S 60

static volatile sig_atomic_t stopSignal = 0;
// The start's release while it can still be revoked, or -1: a stop delivered meanwhile closes it, so the release's
// write fails and the start never runs the program.
static volatile sig_atomic_t releaseFd = -1;

static void onStop(int signal)
{
    stopSignal = signal;
    const int fd = releaseFd;
    if (fd >= 0)
    {
        releaseFd = -1;
        close(fd);
    }
}
static void onChild(int signal) { (void)signal; }

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

// Lets any pending stop signal run its handler (with the stop signals unblocked, whatever mask init was started
// with), then blocks the signals again.
static void takePendingSignals(const sigset_t *waiting, const sigset_t *blocked)
{
    sigprocmask(SIG_SETMASK, waiting, NULL);
    sigprocmask(SIG_BLOCK, blocked, NULL);
}

// One record on the board channel, on a connection of init's own (the supervisor reads every connection), or the
// text on stderr when there is no channel. Bounded: a reader that doesn't take it within 2 s loses it.
static void report(char kind, const char *text)
{
    fprintf(stderr, "nivalo-virtual-init: %s\n", text);
    const char *path = getenv("NIVALO_VIRTUAL_BOARD_SOCKET");
    struct sockaddr_un address;
    if (path == NULL || path[0] == '\0' || strlen(path) >= sizeof(address.sun_path)) return;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, path, strlen(path) + 1U);
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    const struct timeval limit = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0)
    {
        unsigned char record[3 + 256];
        size_t length = strlen(text);
        if (length > 256U) length = 256U;
        record[0] = (unsigned char)kind;
        record[1] = (unsigned char)(length & 0xffU);
        record[2] = (unsigned char)(length >> 8);
        memcpy(record + 3, text, length);
        size_t sent = 0;
        while (sent < 3U + length)
        {
            const ssize_t n = send(fd, record + sent, 3U + length - sent, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            sent += (size_t)n;
        }
    }
    close(fd);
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
    else
    {
        report('S', "[virtual board] the run's serial budget couldn't be created: each start counts its own\r\n");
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

    // As the program decides it (nivaloCheckMode()).
    const char *checks = getenv("NIVALO_VIRTUAL_CHECKS");
    const int checking = checks != NULL && checks[0] != '\0';

    double starts[RESTARTS_ALLOWED + 1];
    int count = 0;
    for (int first = 1;; first = 0)
    {
        takePendingSignals(&waiting, &blocked);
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
            char line[128];
            snprintf(line, sizeof(line), "[virtual board] the board kept restarting (%d times within %d s); stopped\r\n",
                     RESTARTS_ALLOWED, RESTART_WINDOW_S);
            report('S', line);
            return EXIT_RESTART;
        }
        starts[count++] = started;

        // The start waits for a release byte, which init sends only after its last look for a stop.
        int release[2];
        if (pipe2(release, O_CLOEXEC) != 0)
        {
            perror("nivalo-virtual-init: pipe");
            return 1;
        }
        const pid_t child = fork();
        if (child < 0)
        {
            perror("nivalo-virtual-init: fork");
            return 1;
        }
        if (child == 0)
        {
            close(release[1]);
            char go = 0;
            ssize_t got;
            do
            {
                got = read(release[0], &go, 1);
            } while (got < 0 && errno == EINTR);
            if (got != 1) _exit(127);
            close(release[0]);
            signal(SIGTERM, SIG_DFL);
            signal(SIGINT, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            // The program can always be stopped, whatever mask init was started with.
            sigprocmask(SIG_SETMASK, &waiting, NULL);
            // A crash ends the program by its signal; no core file is written anywhere.
            const struct rlimit noCore = {0, 0};
            setrlimit(RLIMIT_CORE, &noCore);
            setenv("NIVALO_VIRTUAL_FIRST_START", first ? "1" : "0", 1);
            char *const childArgv[] = {argv[1], NULL};
            execv(argv[1], childArgv);
            perror("nivalo-virtual-init: exec");
            _exit(127);
        }
        close(release[0]);
        // The release, revocable until it is written: with the stop signals unblocked (whatever mask init was
        // started with), a pending or arriving stop runs its handler, which closes the release, and the write then
        // fails. A stop after the write is a stop of the running program, passed on below.
        releaseFd = release[1];
        sigprocmask(SIG_SETMASK, &waiting, NULL);
        const char go = 1;
        const int fd = releaseFd;
        const int released = stopSignal == 0 && fd >= 0 && write(fd, &go, 1) == 1;
        sigprocmask(SIG_BLOCK, &blocked, NULL);
        if (releaseFd >= 0)
        {
            close(releaseFd);
            releaseFd = -1;
        }
        if (!released)
        {
            // Never started: the child sees the release closed and exits without running the program.
            if (stopSignal == 0) perror("nivalo-virtual-init: release");
            while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
            {
            }
            return stopSignal != 0 ? 128 + stopSignal : 1;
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
        // A check's program ends once its results have left: that is the run's end.
        if (checking && WIFEXITED(status) && WEXITSTATUS(status) == 0) return 0;
        // Any other end is a board restart. The program reported a requested one itself; init reports the rest.
        char cause[96];
        if (WIFSIGNALED(status))
        {
            snprintf(cause, sizeof(cause), "the program crashed (signal %d)", WTERMSIG(status));
            report('R', cause);
        }
        else if (WIFEXITED(status) && WEXITSTATUS(status) != EXIT_RESTART)
        {
            snprintf(cause, sizeof(cause), "the program exited (status %d)", WEXITSTATUS(status));
            report('R', cause);
        }
        // A check is never started again, whatever ended it.
        if (checking) return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
    }
}
