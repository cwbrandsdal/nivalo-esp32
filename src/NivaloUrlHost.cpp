#include "NivaloUrlHost.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

void nivaloUrlHost(const char *url, char *output, size_t capacity)
{
    if (output == NULL || capacity == 0U)
    {
        return;
    }
    output[0] = '\0';
    if (url == NULL)
    {
        return;
    }
    const char *scheme = strstr(url, "://");
    const char *authority = scheme == NULL ? url : scheme + 3;
    // The authority ends at the path, query or fragment; user information ends at its last '@'.
    const size_t authorityLength = strcspn(authority, "/?#");
    const char *host = authority;
    for (size_t index = 0U; index < authorityLength; ++index)
    {
        if (authority[index] == '@')
        {
            host = authority + index + 1U;
        }
    }
    const size_t remaining = authorityLength - (size_t)(host - authority);
    size_t length = 0U;
    if (remaining > 0U && host[0] == '[')
    {
        const char *close = static_cast<const char *>(memchr(host, ']', remaining));
        length = close == NULL ? 0U : (size_t)(close - host) + 1U;
    }
    else
    {
        while (length < remaining && host[length] != ':')
        {
            ++length;
        }
    }
    if (length >= capacity)
    {
        length = capacity - 1U;
    }
    for (size_t index = 0U; index < length; ++index)
    {
        output[index] = (char)tolower((unsigned char)host[index]);
    }
    output[length] = '\0';
}

bool nivaloIsPlainHost(const char *host)
{
    if (host == NULL)
    {
        return false;
    }
    size_t length = 0U;
    for (const char *cursor = host; *cursor != '\0'; ++cursor, ++length)
    {
        const char value = *cursor;
        const bool allowed = (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                             (value >= '0' && value <= '9') || value == '.' || value == '-' || value == '_' ||
                             value == ':' || value == '[' || value == ']';
        if (!allowed || length >= 254U)
        {
            return false;
        }
    }
    // An absolute name may end in one root dot, which does not count toward the 253.
    const size_t name = length > 0U && host[length - 1U] == '.' ? length - 1U : length;
    return name > 0U && name <= 253U;
}

void nivaloDescribeEnvironment(const char *apiUrl, char *output, size_t capacity)
{
    if (output == NULL || capacity == 0U)
    {
        return;
    }
    char host[96];
    nivaloUrlHost(apiUrl, host, sizeof(host));
    static const char Domain[] = ".nivalo.io";
    const size_t length = strlen(host);
    const size_t domain = sizeof(Domain) - 1U;
    const bool nivalo = length > domain && strcmp(host + length - domain, Domain) == 0;
    if (host[0] == '\0')
    {
        snprintf(output, capacity, "no API origin");
    }
    else if (nivalo && strstr(host, "staging") != NULL)
    {
        snprintf(output, capacity, "staging");
    }
    else if (nivalo)
    {
        snprintf(output, capacity, "production");
    }
    else
    {
        snprintf(output, capacity, "API %s", host);
    }
}

bool nivaloUrlOrigin(const char *url, char *output, size_t capacity)
{
    if (output == NULL || capacity == 0U)
    {
        return false;
    }
    output[0] = '\0';
    if (url == NULL)
    {
        return false;
    }
    static const char Scheme[] = "https://";
    for (size_t index = 0U; index < sizeof(Scheme) - 1U; ++index)
    {
        // Stops at the first difference, so a shorter URL ends here at its terminator.
        if (tolower((unsigned char)url[index]) != Scheme[index])
        {
            return false;
        }
    }
    const char *host = url + sizeof(Scheme) - 1U;
    size_t hostLength = 0U;
    while (host[hostLength] != '\0' && host[hostLength] != ':' && host[hostLength] != '/')
    {
        const char c = host[hostLength];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-') ||
            ++hostLength > 253U)
        {
            return false;
        }
    }
    if (hostLength == 0U || host[0] == '.' || host[0] == '-' || host[hostLength - 1U] == '.' ||
        host[hostLength - 1U] == '-')
    {
        return false;
    }
    const char *rest = host + hostLength;
    unsigned long port = 443UL;
    if (*rest == ':')
    {
        ++rest;
        size_t digits = 0U;
        port = 0UL;
        while (rest[digits] >= '0' && rest[digits] <= '9')
        {
            if (digits == 5U)
            {
                return false;
            }
            port = port * 10UL + (unsigned long)(rest[digits] - '0');
            ++digits;
        }
        if (digits == 0U || rest[0] == '0' || port > 65535UL)
        {
            return false;
        }
        rest += digits;
    }
    if (*rest != '\0' && *rest != '/')
    {
        return false;
    }
    const int written = snprintf(output, capacity, "https://%.*s:%lu", (int)hostLength, host, port);
    if (written < 0 || (size_t)written >= capacity)
    {
        output[0] = '\0';
        return false;
    }
    for (char *c = output + sizeof(Scheme) - 1U; *c != ':'; ++c)
    {
        *c = (char)tolower((unsigned char)*c);
    }
    return true;
}

size_t nivaloUrlOriginPrefixLength(const char *url)
{
    char origin[NivaloUrlOriginCapacity];
    if (!nivaloUrlOrigin(url, origin, sizeof(origin)))
    {
        return 0U;
    }
    // "https://" and the host, up to the port, the path or the end.
    const size_t schemeLength = 8U;
    return schemeLength + strcspn(url + schemeLength, ":/");
}