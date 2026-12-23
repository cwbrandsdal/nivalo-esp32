// Helpers for the stored-readings host tests: fixture loading and failure reporting, without the crypto the v1.1
// helpers bring.
#ifndef NIVALO_STORED_TEST_SUPPORT_H
#define NIVALO_STORED_TEST_SUPPORT_H

#include <ArduinoJson.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

namespace storedtest
{
inline int &failures()
{
    static int count = 0;
    return count;
}

inline std::string &context()
{
    static std::string value;
    return value;
}

inline void fail(const char *file, int line, const std::string &message)
{
    failures()++;
    std::fprintf(stderr, "%s:%d: [%s] %s\n", file, line, context().c_str(), message.c_str());
}

#define STORED_CHECK(condition, message)                                                 \
    do                                                                                   \
    {                                                                                    \
        if (!(condition))                                                                \
        {                                                                                \
            std::ostringstream stored_stream;                                            \
            stored_stream << message;                                                    \
            ::storedtest::fail(__FILE__, __LINE__, #condition " -- " + stored_stream.str()); \
        }                                                                                \
    } while (0)

inline int finish(const char *suite, int checked)
{
    if (failures() == 0)
    {
        std::printf("%s: %d cases passed\n", suite, checked);
        return 0;
    }
    std::fprintf(stderr, "%s: %d failure(s) in %d cases\n", suite, failures(), checked);
    return 1;
}

inline std::unique_ptr<DynamicJsonDocument> loadFixture(const std::string &relative)
{
    const std::string path = std::string(NIVALO_PROTOCOL_DIR) + "/" + relative;
    std::ifstream input(path.c_str(), std::ios::binary);
    if (!input)
    {
        std::fprintf(stderr, "cannot read %s\n", path.c_str());
        std::exit(2);
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    std::unique_ptr<DynamicJsonDocument> document(new DynamicJsonDocument(text.size() * 4U + 65536U));
    if (deserializeJson(*document, text) != DeserializationError::Ok)
    {
        std::fprintf(stderr, "cannot parse %s\n", path.c_str());
        std::exit(2);
    }
    return document;
}
} // namespace storedtest

#endif
