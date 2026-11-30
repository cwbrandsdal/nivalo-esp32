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
