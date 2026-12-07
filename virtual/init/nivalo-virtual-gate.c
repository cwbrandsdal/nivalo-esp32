// nivalo-virtual-gate: the first process of a virtual device's sandbox. Before any tenant code exists in
// the sandbox, it asks the run supervisor for a go-ahead over the board channel, and starts nothing without
// one (README, "Virtual board"; nivalo-platform#487). The supervisor answers only while the attempt's lease
// holds by its own clock on the host, so however late a container is activated, the sketch never starts
// without a live authorization. No clock inside the sandbox is involved.
//
//   nivalo-virtual-gate -- <program> [arguments...]
//
// Nivalo Build's entrypoint is
//   /opt/nivalo/virtual/nivalo-virtual-gate -- /opt/nivalo/virtual/nivalo-virtual-init /run/program/program
//
// The gate defines the hosted environment. Each of these that isn't set gets the sandbox's path:
//   NIVALO_VIRTUAL_BOARD_SOCKET  /run/nivalo/board.sock
//   NIVALO_VIRTUAL_MQTT_SOCKET   /run/nivalo/mqtt.sock
//   NIVALO_VIRTUAL_STATE_FILE    /state/nvs.bin
//   NIVALO_VIRTUAL_IDENTITY      /in/identity.json
// It checks them before it asks: the program and NIVALO_VIRTUAL_TIMEOUT (below) can be run, the identity can be
// read, the state file's folder can be written and the MQTT socket is a socket. A program named without a slash is the
// working folder's, as the check reads it: it runs as ./<name>, never as one PATH finds (timeout would search PATH). A failed check starts nothing
// and says why on the board channel, as serial output.
//
// The ask is a 'G' record (empty payload) on the board socket. The answer is one record:
//   'A' with a 4-byte little-endian count of seconds: start, with that whole-run limit (the time left to the
//       run deadline by the supervisor's clock, plus 60 s), at most 3,720;
//   'X' or anything else, or the socket closing: start nothing.
// The whole exchange, connect included, has GO_AHEAD_WAIT_S: a supervisor that accepts and never answers (or
// answers part of a record) ends the gate by its alarm, and nothing starts.
// On a whole 'A' it disarms the alarm and checks the limit, then writes the receipt, a 'K' record (empty payload): the
// program starts now. The supervisor reports a run's end as the program's own only after a 'K', so a gate whose alarm
// fired before it read the 'A' never counts as a program that ran. A 'K' that can't be written whole starts nothing.
// Then it execs NIVALO_VIRTUAL_TIMEOUT --signal=KILL <seconds> <program> [arguments...]: coreutils' timeout, the hard
// backstop for the whole run, at a fixed path (no PATH search), checked before the ask.
#define _GNU_SOURCE
#include <errno.h>
#include <libgen.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef NIVALO_VIRTUAL_TIMEOUT
#define NIVALO_VIRTUAL_TIMEOUT "/usr/bin/timeout"
#endif
#define GO_AHEAD_WAIT_S 30

// The answer's deadline. The gate is the sandbox's first process (PID 1), for which the kernel ignores a signal's
// default action, so the alarm has a handler of its own.
static void onDeadline(int signal)
{
    (void)signal;
    _exit(1);
}

static int readAll(int fd, unsigned char *buffer, size_t length)
{
    size_t got = 0;
    while (got < length)
    {
        const ssize_t n = recv(fd, buffer + got, length - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        got += (size_t)n;
    }
    return 1;
}

static void sendAll(int fd, const void *data, size_t length)
{
    const unsigned char *bytes = data;
    while (length > 0U)
    {
        const ssize_t n = send(fd, bytes, length, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        bytes += n;
        length -= (size_t)n;
    }
}

// Tells the run what stopped the start, as one serial record.
static int refuse(int fd, const char *reason)
{
    char text[256];
    const int length = snprintf(text, sizeof(text), "[virtual board] not started: %s\r\n", reason);
    fprintf(stderr, "nivalo-virtual-gate: %s\n", reason);
    if (fd >= 0 && length > 0)
    {
        const size_t size = (size_t)length < sizeof(text) ? (size_t)length : sizeof(text) - 1U;
        const unsigned char header[3] = {'S', (unsigned char)(size & 0xffU), (unsigned char)(size >> 8)};
        sendAll(fd, header, sizeof(header));
        sendAll(fd, text, size);
    }
    return 1;
}

static const char *setting(const char *name, const char *sandboxPath)
{
    const char *value = getenv(name);
    if (value == NULL || value[0] == '\0')
    {
        setenv(name, sandboxPath, 1);
        value = getenv(name);
    }
    return value;
}

// NULL when the hosted environment is usable, otherwise why not.
static const char *check(const char *program, char *reason, size_t size)
{
    const char *identity = setting("NIVALO_VIRTUAL_IDENTITY", "/in/identity.json");
    const char *state = setting("NIVALO_VIRTUAL_STATE_FILE", "/state/nvs.bin");
    const char *mqtt = setting("NIVALO_VIRTUAL_MQTT_SOCKET", "/run/nivalo/mqtt.sock");
    struct stat info;
    if (access(NIVALO_VIRTUAL_TIMEOUT, X_OK) != 0) snprintf(reason, size, "%s can't be run", NIVALO_VIRTUAL_TIMEOUT);
    // A regular file it may run: a folder (an empty name is ./) passes access() but can't be run.
    else if (stat(program, &info) != 0 || !S_ISREG(info.st_mode) || access(program, X_OK) != 0)
        snprintf(reason, size, "the program %.120s can't be run", program);
    else if (access(identity, R_OK) != 0) snprintf(reason, size, "the identity %s can't be read", identity);
    else if (stat(mqtt, &info) != 0 || !S_ISSOCK(info.st_mode)) snprintf(reason, size, "no MQTT relay at %s", mqtt);
    else
    {
        char folder[256];
        snprintf(folder, sizeof(folder), "%s", state);
        if (access(dirname(folder), W_OK) != 0) snprintf(reason, size, "the state folder for %s isn't writable", state);
        else return NULL;
    }
    return reason;
}

int main(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[1], "--") != 0)
    {
        fprintf(stderr, "usage: nivalo-virtual-gate -- <program> [arguments...]\n");
        return 2;
    }
    // The program exactly as it is checked and run: a bare name is the working folder's.
    const char *program = argv[2];
    char local[4096];
    if (strchr(program, '/') == NULL)
    {
        const int length = snprintf(local, sizeof(local), "./%s", program);
        if (length < 0 || (size_t)length >= sizeof(local)) return refuse(-1, "the program's name is too long");
        program = local;
    }
    // No answer in time is a refusal: the alarm ends the gate.
    struct sigaction deadline;
    memset(&deadline, 0, sizeof(deadline));
    deadline.sa_handler = onDeadline;
    sigaction(SIGALRM, &deadline, NULL);
    sigset_t alarmOnly;
    sigemptyset(&alarmOnly);
    sigaddset(&alarmOnly, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &alarmOnly, NULL);
    alarm(GO_AHEAD_WAIT_S);
    const char *path = setting("NIVALO_VIRTUAL_BOARD_SOCKET", "/run/nivalo/board.sock");
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(address.sun_path)) return refuse(-1, "the board socket's path is too long");
    memcpy(address.sun_path, path, strlen(path) + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0)
    {
        return refuse(-1, "no board channel");
    }
    char reason[192];
    if (check(program, reason, sizeof(reason)) != NULL) return refuse(fd, reason);

    const unsigned char request[3] = {'G', 0, 0};
    if (send(fd, request, sizeof(request), MSG_NOSIGNAL) != (ssize_t)sizeof(request)) return 1;
    unsigned char header[3];
    unsigned char payload[4];
    if (!readAll(fd, header, sizeof(header)) || header[0] != 'A' || header[1] != 4 || header[2] != 0 ||
        !readAll(fd, payload, sizeof(payload)))
    {
        return 1;
    }
    // Disarmed before the receipt: once the supervisor has a 'K', nothing but the program ends the sandbox.
    alarm(0);
    signal(SIGALRM, SIG_DFL);
    const uint32_t seconds = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) | ((uint32_t)payload[2] << 16) |
                             ((uint32_t)payload[3] << 24);
    if (seconds == 0U || seconds > 3660U + 60U) return 1;
    char limit[16];
    snprintf(limit, sizeof(limit), "%u", (unsigned)seconds);
    const int commandCount = argc - 2;
    char **timeoutArgv = calloc((size_t)commandCount + 4U, sizeof(char *));
    if (timeoutArgv == NULL) return 1;
    timeoutArgv[0] = (char *)NIVALO_VIRTUAL_TIMEOUT;
    timeoutArgv[1] = (char *)"--signal=KILL";
    timeoutArgv[2] = limit;
    timeoutArgv[3] = (char *)program;
    for (int i = 1; i < commandCount; ++i) timeoutArgv[3 + i] = argv[2 + i];
    timeoutArgv[3 + commandCount] = NULL;
    // The receipt, right before the program starts: only an exec of the checked backstop can still fail after it.
    const unsigned char received[3] = {'K', 0, 0};
    if (send(fd, received, sizeof(received), MSG_NOSIGNAL) != (ssize_t)sizeof(received)) return 1;
    close(fd);
    execv(NIVALO_VIRTUAL_TIMEOUT, timeoutArgv);
    return 1;
}
