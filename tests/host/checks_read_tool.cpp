// checks_read_tool <file>: what the virtual board makes of a checks file (virtual/check/CheckFile.h), as JSON on
// stdout: {"statements":[...]} or {"error":{"line":..,"column":..,"error":".."}}. verify_checks_examples.py runs it
// on every file of checks/examples.json.
#include "CheckFile.h"

#include <stdio.h>

#include <string>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    FILE *file = fopen(argv[1], "rb");
    if (file == NULL) return 2;
    std::string text;
    char buffer[4096];
    size_t got = 0U;
    while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0U) text.append(buffer, got);
    fclose(file);
    const nivalo_check::File checks = nivalo_check::parse(text);
    if (!checks.ok)
    {
        printf("{\"error\":{\"line\":%d,\"column\":%d,\"error\":%s}}\n", checks.errorLine, checks.errorColumn,
               nivalo_check::jsonString(checks.error).c_str());
        return 0;
    }
    std::string out = "{\"statements\":[";
    for (size_t i = 0; i < checks.statements.size(); ++i)
    {
        if (i > 0U) out += ",";
        out += nivalo_check::statementJson(checks.statements[i]);
    }
    printf("%s]}\n", out.c_str());
    return 0;
}
