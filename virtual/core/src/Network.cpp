// Networking on the virtual board: a connected Wi-Fi station with nothing behind it, plain clients and HTTP
// refused, and the one way out, the broker connection over the run's MQTT relay (WiFiClientSecure.h).
#include <HTTPClient.h>
#include <NivaloVirtualBoard.h>
#include <WiFi.h>

#include "../../check/CheckMode.h"
#include "../../check/CheckNivalo.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <thread>

WiFiClass WiFi;

// Board.cpp's: the service's idle wait watches the broker connection and its buffered bytes.
extern std::atomic<int> nivaloVirtualBrokerSocket;
std::atomic<bool> nivaloVirtualBrokerBuffered{false};

namespace
{
bool plainClientSaid = false;
bool httpSaid = false;

void sayOnce(bool &said, const char *line)
{
    if (said) return;
    said = true;
    nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), strlen(line));
}
} // namespace

// --- WiFi --------------------------------------------------------------------------------------------------------

wl_status_t WiFiClass::begin(const char *, const char *, int32_t, const uint8_t *, bool) { return WL_CONNECTED; }
wl_status_t WiFiClass::status() { return WL_CONNECTED; }
bool WiFiClass::disconnect(bool, bool) { return true; }
bool WiFiClass::reconnect() { return true; }
bool WiFiClass::mode(wifi_mode_t) { return true; }
wifi_mode_t WiFiClass::getMode() { return WIFI_MODE_STA; }
// Synthetic: a good signal, so nothing in a sketch or the SDK reads a virtual device as badly placed.
int32_t WiFiClass::RSSI() { return -55; }
IPAddress WiFiClass::localIP() { return IPAddress(10, 254, 0, 2); }
IPAddress WiFiClass::gatewayIP() { return IPAddress(10, 254, 0, 1); }
IPAddress WiFiClass::subnetMask() { return IPAddress(255, 255, 255, 0); }

String WiFiClass::macAddress()
{
    uint8_t mac[6];
    (void)esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char text[18];
    snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return String(text);
}

int WiFiClass::hostByName(const char *, IPAddress &result)
{
    result = INADDR_NONE;
    return 0;
}

// --- Plain clients and HTTP: refused -------------------------------------------------------------------------------

int WiFiClient::connect(IPAddress, uint16_t)
{
    sayOnce(plainClientSaid, "[virtual device] WiFiClient isn't available on the virtual device; the connection was refused\r\n");
    return 0;
}

int WiFiClient::connect(const char *host, uint16_t port)
{
    (void)host;
    return connect(IPAddress(), port);
}

bool HTTPClient::begin(WiFiClient &, const String &url) { return begin(url); }

bool HTTPClient::begin(const String &)
{
    sayOnce(httpSaid, "[virtual device] HTTPClient isn't available on the virtual device; the request was refused\r\n");
    return false;
}

int HTTPClient::GET() { return HTTPC_ERROR_CONNECTION_REFUSED; }
int HTTPClient::POST(const String &) { return HTTPC_ERROR_CONNECTION_REFUSED; }
int HTTPClient::sendRequest(const char *, const String &) { return HTTPC_ERROR_CONNECTION_REFUSED; }

String HTTPClient::errorToString(int error)
{
    switch (error)
    {
    case HTTPC_ERROR_CONNECTION_REFUSED: return String("connection refused (no network on the virtual device)");
    case HTTPC_ERROR_NOT_CONNECTED: return String("not connected");
    default: return String("error");
    }
}

// --- The broker connection over the relay ---------------------------------------------------------------------------

namespace
{
// The credential's broker endpoint the program may connect to; set by the virtual provisioning
// (NivaloProvisioningVirtual.cpp) from the identity file.
char allowedHost[128] = {0};
uint16_t allowedPort = 0U;

// A connect or a write waits at most the client's connection timeout (setConnectionTimeout(), which the SDK sets),
// so a relay that stops reading or a full listen queue never stalls the service until its watchdog restarts the board.
const unsigned long DefaultTimeoutMs = 30000UL;

std::chrono::steady_clock::time_point deadlineIn(unsigned long timeoutMs)
{
    return std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs > 0UL ? timeoutMs : DefaultTimeoutMs);
}

int millisecondsLeft(std::chrono::steady_clock::time_point deadline)
{
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    return left.count() <= 0 ? 0 : (left.count() > 1000 ? 1000 : (int)left.count());
}

// An error after which the connection is no use: anything but "try again".
bool hardError(int error) { return error != EAGAIN && error != EWOULDBLOCK && error != EINTR; }
} // namespace

void nivaloVirtualAllowBroker(const char *host, uint16_t port)
{
    snprintf(allowedHost, sizeof(allowedHost), "%s", host != nullptr ? host : "");
    allowedPort = port;
}

WiFiClientSecure::WiFiClientSecure() { _connectionTimeoutMs = (uint32_t)DefaultTimeoutMs; }
WiFiClientSecure::~WiFiClientSecure() { stop(); }

int WiFiClientSecure::connect(IPAddress, uint16_t)
{
    snprintf(_lastError, sizeof(_lastError), "connections by address aren't available on the virtual device");
    return 0;
}

int WiFiClientSecure::connect(const char *host, uint16_t port)
{
    stop();
    if (host == nullptr || allowedHost[0] == '\0' || strcmp(host, allowedHost) != 0 || port != allowedPort)
    {
        snprintf(_lastError, sizeof(_lastError), "only the device's broker is reachable from the virtual device");
        return 0;
    }
    if (nivaloCheckMode())
    {
        nivaloCheckNivaloConnect();
        _check = true;
        _lastError[0] = '\0';
        return 1;
    }
    const char *path = getenv("NIVALO_VIRTUAL_MQTT_SOCKET");
    if (path == nullptr || path[0] == '\0' || strlen(path) >= sizeof(((sockaddr_un *)nullptr)->sun_path))
    {
        snprintf(_lastError, sizeof(_lastError), "no MQTT relay (NIVALO_VIRTUAL_MQTT_SOCKET)");
        return 0;
    }
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        snprintf(_lastError, sizeof(_lastError), "socket: %s", strerror(errno));
        return 0;
    }
    sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, path, strlen(path) + 1U);
    // A Unix socket whose listen queue is full refuses a non-blocking connect with EAGAIN: try again until the
    // deadline. One that is in progress completes when the socket turns writable.
    const std::chrono::steady_clock::time_point deadline = deadlineIn(connectionTimeout());
    for (;;)
    {
        if (::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0) break;
        const int error = errno;
        if (error == EINPROGRESS)
        {
            pollfd ready = {fd, POLLOUT, 0};
            int result = 0;
            socklen_t size = sizeof(result);
            while (poll(&ready, 1, millisecondsLeft(deadline)) == 0 && millisecondsLeft(deadline) > 0)
            {
            }
            if ((ready.revents & POLLOUT) != 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &result, &size) == 0 &&
                result == 0)
            {
                break;
            }
            snprintf(_lastError, sizeof(_lastError), "the MQTT relay didn't answer");
            close(fd);
            return 0;
        }
        if ((error == EAGAIN || error == EINTR) && millisecondsLeft(deadline) > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        snprintf(_lastError, sizeof(_lastError), "the MQTT relay didn't answer: %s", strerror(error));
        close(fd);
        return 0;
    }
    _socket = fd;
    _start = _end = 0U;
    _lastError[0] = '\0';
    nivaloVirtualBrokerSocket.store(fd, std::memory_order_release);
    return 1;
}

size_t WiFiClientSecure::write(const uint8_t *buf, size_t size)
{
    if (_check)
    {
        if (!nivaloCheckNivaloOpen() || buf == nullptr) return 0U;
        nivaloCheckNivaloFromDevice(buf, size);
        return size;
    }
    if (_socket < 0 || buf == nullptr) return 0U;
    // Every byte by the deadline, or the connection closes: a packet cut short leaves the stream unusable, so the
    // caller (PubSubClient) sees fewer bytes than it wrote and connects again.
    const std::chrono::steady_clock::time_point deadline = deadlineIn(connectionTimeout());
    size_t sent = 0;
    while (sent < size)
    {
        const ssize_t n = send(_socket, buf + sent, size - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0)
        {
            sent += (size_t)n;
            continue;
        }
        const int error = n < 0 ? errno : EPIPE;
        if (!hardError(error) && millisecondsLeft(deadline) > 0)
        {
            pollfd ready = {_socket, POLLOUT, 0};
            (void)poll(&ready, 1, millisecondsLeft(deadline));
            if ((ready.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0) continue;
        }
        snprintf(_lastError, sizeof(_lastError), hardError(error) ? "the MQTT relay closed the connection"
                                                                  : "the MQTT relay stopped reading");
        stop();
        break;
    }
    return sent;
}

// Reads what has arrived, waiting at most timeoutMs for the first byte; false once the relay closed.
bool WiFiClientSecure::fill(int timeoutMs)
{
    if (_socket < 0) return false;
    if (_start < _end) return true;
    pollfd fd = {_socket, POLLIN, 0};
    const int ready = poll(&fd, 1, timeoutMs);
    if (ready <= 0) return true;
    const ssize_t n = recv(_socket, _buffer, sizeof(_buffer), MSG_DONTWAIT);
    if (n > 0)
    {
        _start = 0U;
        _end = (size_t)n;
        nivaloVirtualBrokerBuffered.store(true, std::memory_order_release);
        return true;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return true;
    snprintf(_lastError, sizeof(_lastError), "the MQTT relay closed the connection");
    stop();
    return false;
}

int WiFiClientSecure::available()
{
    if (_check) return (int)nivaloCheckNivaloAvailable();
    if (!fill(0)) return 0;
    const int count = (int)(_end - _start);
    if (count == 0) nivaloVirtualBrokerBuffered.store(false, std::memory_order_release);
    return count;
}

int WiFiClientSecure::read()
{
    uint8_t c;
    return read(&c, 1) == 1 ? c : -1;
}

int WiFiClientSecure::read(uint8_t *buf, size_t size)
{
    if (_check)
    {
        const size_t taken = buf != nullptr ? nivaloCheckNivaloToDevice(buf, size) : 0U;
        return taken == 0U ? -1 : (int)taken;
    }
    if (!fill(0) || _start == _end) return -1;
    const size_t take = size < _end - _start ? size : _end - _start;
    memcpy(buf, _buffer + _start, take);
    _start += take;
    if (_start == _end) nivaloVirtualBrokerBuffered.store(false, std::memory_order_release);
    return (int)take;
}

int WiFiClientSecure::peek()
{
    if (_check) return nivaloCheckNivaloPeek();
    if (!fill(0) || _start == _end) return -1;
    return _buffer[_start];
}

void WiFiClientSecure::stop()
{
    if (_check)
    {
        nivaloCheckNivaloClose();
        _check = false;
    }
    if (_socket >= 0)
    {
        int expected = _socket;
        (void)nivaloVirtualBrokerSocket.compare_exchange_strong(expected, -1);
        close(_socket);
        _socket = -1;
    }
    _start = _end = 0U;
    nivaloVirtualBrokerBuffered.store(false, std::memory_order_release);
}

uint8_t WiFiClientSecure::connected()
{
    if (_check) return nivaloCheckNivaloOpen() || nivaloCheckNivaloAvailable() > 0U ? 1 : 0;
    if (_socket < 0) return 0;
    if (_start < _end) return 1;
    // A closed relay shows as readable with nothing to read, a broken one as an error.
    pollfd fd = {_socket, POLLIN, 0};
    if (poll(&fd, 1, 0) > 0)
    {
        if ((fd.revents & (POLLERR | POLLNVAL)) != 0)
        {
            stop();
            return 0;
        }
        char probe;
        const ssize_t n = recv(_socket, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
        if (n == 0 || (n < 0 && hardError(errno)))
        {
            stop();
            return 0;
        }
    }
    return 1;
}

int WiFiClientSecure::lastError(char *buf, const size_t size)
{
    if (buf != nullptr && size > 0U) snprintf(buf, size, "%s", _lastError);
    return _lastError[0] == '\0' ? 0 : -1;
}
