// nivalo-virtual-gate: the first process of a virtual device's sandbox. Before any tenant code exists in
// the sandbox, it asks the run supervisor for a go-ahead over the board channel, and starts nothing without
// one (README, "Virtual board"; nivalo-platform#487). The supervisor answers only while the attempt's lease
// holds by its own clock on the host, so however late a container is activated, the sketch never starts
// without a live authorization. No clock inside the sandbox is involved.
//
//   nivalo-virtual-gate <timeout program> <command...>
//
// It connects to NIVALO_VIRTUAL_BOARD_SOCKET and sends a 'G' record (empty payload). The answer is one record:
//   'A' with a 4-byte little-endian count of seconds: start, with that whole-run limit (the time left to the
//       run deadline by the supervisor's clock, plus 60 s);
//   'X' or anything else, or the socket closing: start nothing.
// On 'A' it execs <timeout program> --signal=KILL <seconds> <command...>.
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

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

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: nivalo-virtual-gate <timeout program> <command...>\n");
        return 2;
    }
    const char *path = getenv("NIVALO_VIRTUAL_BOARD_SOCKET");
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (path == NULL || strlen(path) >= sizeof(address.sun_path)) return 1;
    memcpy(address.sun_path, path, strlen(path) + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) return 1;
    const unsigned char request[3] = {'G', 0, 0};
    if (send(fd, request, sizeof(request), MSG_NOSIGNAL) != (ssize_t)sizeof(request)) return 1;
    unsigned char header[3];
    unsigned char payload[4];
    if (!readAll(fd, header, sizeof(header)) || header[0] != 'A' || header[1] != 4 || header[2] != 0 ||
        !readAll(fd, payload, sizeof(payload)))
    {
        return 1;
    }
    close(fd);
    const uint32_t seconds = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) | ((uint32_t)payload[2] << 16) |
                             ((uint32_t)payload[3] << 24);
    if (seconds == 0U || seconds > 3660U + 60U) return 1;
    char limit[16];
    snprintf(limit, sizeof(limit), "%u", (unsigned)seconds);
    const int commandCount = argc - 2;
    char **timeoutArgv = calloc((size_t)commandCount + 4U, sizeof(char *));
    if (timeoutArgv == NULL) return 1;
    timeoutArgv[0] = argv[1];
    timeoutArgv[1] = "--signal=KILL";
    timeoutArgv[2] = limit;
    for (int i = 0; i < commandCount; ++i) timeoutArgv[3 + i] = argv[2 + i];
    timeoutArgv[3 + commandCount] = NULL;
    execv(argv[1], timeoutArgv);
    return 1;
}
