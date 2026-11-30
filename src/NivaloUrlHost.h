#ifndef NIVALO_URL_HOST_H
#define NIVALO_URL_HOST_H

// What of a configured URL may be shown on the serial console: its host only. User information
// ("token@"), port, path, query and fragment, any of which can carry a credential or a signature,
// never are.

#include <stddef.h>

// The lowercase host of a URL ("https://user:secret@Host:8443/p?q" gives "host"; an IPv6 literal
// keeps its brackets), cut to capacity; "" when there is none.
void nivaloUrlHost(const char *url, char *output, size_t capacity);
// "production" or "staging" for a nivalo.io host, otherwise "API <host>"; "no API origin" without one.
void nivaloDescribeEnvironment(const char *apiUrl, char *output, size_t capacity);
// A host name or IP address and nothing else: 1-253 bytes of letters, digits, '.', '-', '_', and
// ':', '[' and ']' for IPv6, and for an absolute name one more trailing '.'. A scheme, user information, a path, a query, a fragment, whitespace or
// any other byte fails, so such a value can be neither used as a host nor printed.
bool nivaloIsPlainHost(const char *host);

// Room for nivaloUrlOrigin(): "https://", a 253-byte host, ":65535" and the terminator.
static const size_t NivaloUrlOriginCapacity = 8U + 253U + 6U + 1U;
// The origin of an HTTPS URL as "https://<host>:<port>": scheme and host in any letter case,
// written lower-cased, the port written out (443 when absent). The host is a name or IPv4 address
// (no user information); a path, if any, starts with '/' and is not part of the origin. False, with
// "" written, for anything else.
bool nivaloUrlOrigin(const char *url, char *output, size_t capacity);
// The length of url's "scheme://host" when nivaloUrlOrigin() accepts url, else 0.
size_t nivaloUrlOriginPrefixLength(const char *url);

#endif
