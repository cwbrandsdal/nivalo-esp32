// The virtual gate's go-ahead receipt (README, "Starting a run"; nivalo-platform#487): the real nivalo-virtual-gate,
// run against a fake run supervisor on a Unix socket. Nivalo Build's supervisor reports a run's end as the program's
// own only after the gate's 'K', so the receipt must mean that the program starts. Checked here:
// - a whole 'A' gets one 'K' (empty payload), and the program runs, a program named without a slash included (the
//   working folder's, as the gate checks it, never one PATH finds);
// - an 'X', or an 'A' with a limit of 0 or past 3,720 s, gets no 'K' and runs nothing;
// - a program that is no file it can run (an empty name, which is the working folder) gets refused before the ask.
//
//   nivalo_virtual_gate_tests <path to nivalo-virtual-gate>
//
// Fixtures live in a fresh folder under /tmp (the socket paths must stay short), removed at the end.
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>

namespace
{
int failures = 0;

void check(bool condition, const char *what)
{
    if (!condition)
    {
        fprintf(stderr, "FAILED: %s\n", what);
        ++failures;
    }
}

// A Unix socket bound and listening at the path.
int listenAt(const std::string &path)
{
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) return -1;
    memcpy(address.sun_path, path.c_str(), path.size() + 1);
    unlink(path.c_str());
    if (bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 || listen(fd, 4) != 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

// Waits up to 10 s for the descriptor to be readable.
bool readable(int fd)
{
    pollfd entry{fd, POLLIN, 0};
    return poll(&entry, 1, 10000) == 1;
}

// Everything the connection sends until it closes (or 10 s pass).
std::string drain(int fd)
{
    std::string got;
    char buffer[256];
    while (readable(fd))
    {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got.append(buffer, static_cast<size_t>(n));
    }
    return got;
}

struct Outcome
{
    bool asked = false;
    std::string after;   // what the gate wrote after the answer
    std::string refusal; // everything it wrote instead of asking
    int exitCode = -1;
    bool ran = false;
};

// One run of the gate: the fake supervisor answers its 'G' with ANSWER. The program is /bin/sh touching the marker, or,
// with BARE, the program named BARE (the folder's own script "touch-marker"), run from the folder with PATH not reaching it.
Outcome run(const char *gate, const std::string &folder, const std::string &answer, const char *bare = nullptr)
{
    Outcome outcome;
    const std::string board = folder + "/board.sock";
    const std::string marker = folder + "/ran";
    unlink(marker.c_str());
    const int listener = listenAt(board);
    if (listener < 0)
    {
        check(false, "the board socket can be bound");
        return outcome;
    }

    const pid_t child = fork();
    if (child == 0)
    {
        setenv("NIVALO_VIRTUAL_BOARD_SOCKET", board.c_str(), 1);
        setenv("NIVALO_VIRTUAL_MQTT_SOCKET", (folder + "/mqtt.sock").c_str(), 1);
        setenv("NIVALO_VIRTUAL_STATE_FILE", (folder + "/state/nvs.bin").c_str(), 1);
        setenv("NIVALO_VIRTUAL_IDENTITY", (folder + "/identity.json").c_str(), 1);
        if (bare != nullptr)
        {
            if (chdir(folder.c_str()) != 0) _exit(127);
            setenv("PATH", "/usr/bin:/bin", 1);
            execl(gate, gate, "--", bare, static_cast<char *>(nullptr));
            _exit(127);
        }
        const std::string touch = "touch " + marker;
        execl(gate, gate, "--", "/bin/sh", "-c", touch.c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }

    if (readable(listener))
    {
        const int connection = accept(listener, nullptr, nullptr);
        unsigned char ask[3] = {};
        size_t got = 0;
        while (connection >= 0 && got < sizeof(ask) && readable(connection))
        {
            const ssize_t n = recv(connection, ask + got, sizeof(ask) - got, 0);
            if (n <= 0) break;
            got += static_cast<size_t>(n);
        }
        outcome.asked = got == sizeof(ask) && ask[0] == 'G' && ask[1] == 0 && ask[2] == 0;
        if (outcome.asked && send(connection, answer.data(), answer.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(answer.size()))
            outcome.after = drain(connection);
        else if (!outcome.asked && connection >= 0)
            outcome.refusal = std::string(reinterpret_cast<const char *>(ask), got) + drain(connection);
        if (connection >= 0) close(connection);
    }
    close(listener);

    int status = 0;
    if (waitpid(child, &status, 0) == child && WIFEXITED(status)) outcome.exitCode = WEXITSTATUS(status);
    outcome.ran = access(marker.c_str(), F_OK) == 0;
    unlink(marker.c_str());
    unlink(board.c_str());
    return outcome;
}

std::string goAhead(uint32_t seconds)
{
    const char record[7] = {'A', 4, 0, static_cast<char>(seconds & 0xffU), static_cast<char>((seconds >> 8) & 0xffU),
                            static_cast<char>((seconds >> 16) & 0xffU), static_cast<char>((seconds >> 24) & 0xffU)};
    return std::string(record, sizeof(record));
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr, "usage: nivalo_virtual_gate_tests <nivalo-virtual-gate>\n");
        return 2;
    }
    // The gate by its absolute path: a bare-name run changes the working folder first.
    char gate[4096];
    if (realpath(argv[1], gate) == nullptr)
    {
        fprintf(stderr, "FAILED: no gate at %s\n", argv[1]);
        return 1;
    }
    char folderTemplate[] = "/tmp/nvgateXXXXXX";
    if (mkdtemp(folderTemplate) == nullptr)
    {
        fprintf(stderr, "FAILED: no fixture folder\n");
        return 1;
    }
    const std::string folder = folderTemplate;
    // What the gate checks before it asks: a readable identity, an MQTT socket, a writable state folder.
    FILE *identity = fopen((folder + "/identity.json").c_str(), "w");
    if (identity != nullptr)
    {
        fputs("{}", identity);
        fclose(identity);
    }
    mkdir((folder + "/state").c_str(), 0700);
    const int mqtt = listenAt(folder + "/mqtt.sock");
    check(mqtt >= 0, "the MQTT socket can be bound");
    // A program of the folder's own, for a gate given its bare name.
    const std::string script = folder + "/touch-marker";
    FILE *program = fopen(script.c_str(), "w");
    if (program != nullptr)
    {
        fprintf(program, "#!/bin/sh\ntouch '%s/ran'\n", folder.c_str());
        fclose(program);
        chmod(script.c_str(), 0700);
    }

    const Outcome started = run(gate, folder, goAhead(60));
    check(started.asked, "the gate asks with an empty 'G'");
    check(started.after == std::string("K\0\0", 3), "a whole 'A' gets one 'K' with an empty payload");
    check(started.ran && started.exitCode == 0, "after its 'K' the program runs");

    const Outcome refused = run(gate, folder, std::string("X\0\0", 3));
    check(refused.asked, "the gate asks before a refusal");
    check(refused.after.empty(), "an 'X' gets no 'K'");
    check(!refused.ran && refused.exitCode == 1, "after an 'X' nothing runs");

    const Outcome noLimit = run(gate, folder, goAhead(0));
    check(noLimit.after.empty(), "an 'A' with a limit of 0 gets no 'K'");
    check(!noLimit.ran && noLimit.exitCode == 1, "after an 'A' with a limit of 0 nothing runs");

    const Outcome pastLimit = run(gate, folder, goAhead(3721));
    check(pastLimit.asked, "the gate asks before a limit past 3,720 s");
    check(pastLimit.after.empty(), "an 'A' with a limit past 3,720 s gets no 'K'");
    check(!pastLimit.ran && pastLimit.exitCode == 1, "after an 'A' with a limit past 3,720 s nothing runs");

    const Outcome bare = run(gate, folder, goAhead(60), "touch-marker");
    check(bare.after == std::string("K\0\0", 3), "a program named without a slash gets its 'K'");
    check(bare.ran && bare.exitCode == 0, "the program named without a slash is the one checked and run");

    const Outcome empty = run(gate, folder, goAhead(60), "");
    // Exactly one serial record saying why, and nothing else: no ask, no 'K'.
    const std::string &said = empty.refusal;
    const size_t saidLength = said.size() >= 3 ? static_cast<unsigned char>(said[1]) | static_cast<size_t>(static_cast<unsigned char>(said[2])) << 8 : 0;
    check(!empty.asked && said.size() >= 3 && said[0] == 'S' && said.size() == 3 + saidLength,
          "a program that is no file gets one serial refusal and nothing else: no ask, no 'K'");
    check(!empty.ran && empty.exitCode == 1, "a program that is no file runs nothing");

    if (mqtt >= 0) close(mqtt);
    unlink((folder + "/mqtt.sock").c_str());
    unlink((folder + "/identity.json").c_str());
    unlink(script.c_str());
    rmdir((folder + "/state").c_str());
    rmdir(folder.c_str());
    if (failures == 0) puts("gate: ok");
    return failures == 0 ? 0 : 1;
}
