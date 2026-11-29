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

#endif
