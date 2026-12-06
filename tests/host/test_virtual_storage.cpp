// The virtual board's store (virtual/core/src/Storage.cpp) keeps the SDK's boot counter and journal, so what a
// restart finds must be exactly the writes that succeeded. Checked here:
// - a write whose save fails changes nothing, for this handle or any other, and a later save by another handle
//   never makes it durable (a fresh process reads the file back);
// - whether the store was empty is decided when the program starts: a sketch's own settings written before
//   Nivalo.begin() don't make a fresh store look used;
// - a named partition other than "nvs" is refused, never aliased to the SDK's;
// - a read-only open of a namespace that was never created fails and creates nothing;
// - Preferences report every stored type;
// - nvs_flash_erase() erases the file too.
// Fixtures live in a folder of the test's own, made under NIVALO_STORAGE_TEST_FOLDER (or /tmp), and only the files
// the test made are removed.
#include <NivaloVirtualBoard.h>
#include <Preferences.h>
#include <nvs.h>
#include <nvs_flash.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

// Runs this program again, with the same store file, in a fresh process for the given phase; true if it passed.
bool phase(const char *self, const char *name)
{
    const pid_t child = fork();
    if (child < 0) return false;
    if (child == 0)
    {
        setenv("NIVALO_STORAGE_TEST_PHASE", name, 1);
        execl(self, self, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    pid_t reaped;
    do
    {
        reaped = waitpid(child, &status, 0);
    } while (reaped < 0 && errno == EINTR);
    return reaped == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

uint32_t readBoot()
{
    nvs_handle_t handle;
    uint32_t boot = 0U;
    if (nvs_open("nivalo-dev", NVS_READONLY, &handle) != ESP_OK) return 0xffffffffU;
    const esp_err_t read = nvs_get_u32(handle, "boot", &boot);
    nvs_close(handle);
    return read == ESP_OK ? boot : 0xfffffffeU;
}

// Removes what the test made, and nothing else.
void removeFixtures(const std::string &base)
{
    const char *files[] = {"/state/nvs.bin", "/state/nvs.bin.tmp", "/state-away/nvs.bin", "/state-away/nvs.bin.tmp"};
    for (const char *file : files) (void)unlink((base + file).c_str());
    (void)rmdir((base + "/state").c_str());
    (void)rmdir((base + "/state-away").c_str());
    (void)rmdir(base.c_str());
}
} // namespace

int main(int, char **argv)
{
    const char *which = getenv("NIVALO_STORAGE_TEST_PHASE");
    if (which != NULL && strcmp(which, "after-failure") == 0)
    {
        // A fresh start: boot is 10 (the write of 11 failed), and the other handle's key is there.
        check(!nivaloVirtualStoreEmptyAtStart(), "a store with keys isn't empty at the next start");
        check(readBoot() == 10U, "a failed write never reaches the file");
        nvs_handle_t handle;
        uint8_t other = 0U;
        check(nvs_open("sketch", NVS_READONLY, &handle) == ESP_OK && nvs_get_u8(handle, "other", &other) == ESP_OK &&
                  other == 7U,
              "the other handle's write is durable");
        return failures == 0 ? 0 : 1;
    }
    if (which != NULL && strcmp(which, "after-erase") == 0)
    {
        check(nivaloVirtualStoreEmptyAtStart(), "an erased store is empty at the next start");
        return failures == 0 ? 0 : 1;
    }

    // A folder of the test's own; the store's folder inside it is renamed away to make a save fail, and back.
    const char *parent = getenv("NIVALO_STORAGE_TEST_FOLDER");
    std::string pattern = std::string(parent != NULL && parent[0] != '\0' ? parent : "/tmp") + "/nivalo-storage-XXXXXX";
    if (parent != NULL) (void)mkdir(parent, 0700);
    if (mkdtemp(&pattern[0]) == NULL)
    {
        fprintf(stderr, "FAILED: can't make a test folder under %s\n", parent != NULL ? parent : "/tmp");
        return 1;
    }
    const std::string base = pattern;
    const std::string live = base + "/state";
    const std::string away = base + "/state-away";
    check(mkdir(live.c_str(), 0700) == 0, "test folders");
    setenv("NIVALO_VIRTUAL_STATE_FILE", (live + "/nvs.bin").c_str(), 1);

    // The sketch's own setting first, as a setup() before Nivalo.begin() might: the store was still fresh at start.
    nvs_handle_t sketch;
    check(nvs_open("sketch", NVS_READWRITE, &sketch) == ESP_OK, "open the sketch's namespace");
    check(nvs_set_u8(sketch, "brightness", 3U) == ESP_OK, "the sketch's own setting");
    check(nivaloVirtualStoreEmptyAtStart(), "a store empty at start stays fresh after the sketch's own write");

    nvs_handle_t sdk;
    check(nvs_open("nivalo-dev", NVS_READWRITE, &sdk) == ESP_OK, "open the SDK's namespace");
    check(nvs_set_u32(sdk, "boot", 10U) == ESP_OK && nvs_commit(sdk) == ESP_OK, "boot 10 written");

    // The save of boot 11 fails: the write is refused and undone, for every handle.
    check(rename(live.c_str(), away.c_str()) == 0, "move the store's folder away");
    check(nvs_set_u32(sdk, "boot", 11U) != ESP_OK, "a write whose save fails is refused");
    check(readBoot() == 10U, "a refused write isn't visible to another handle");
    uint32_t boot = 0U;
    check(nvs_get_u32(sdk, "boot", &boot) == ESP_OK && boot == 10U, "a refused write isn't visible to its own handle");
    check(rename(away.c_str(), live.c_str()) == 0, "bring the store's folder back");
    // Another handle's write saves the whole store: boot stays 10 in it.
    check(nvs_set_u8(sketch, "other", 7U) == ESP_OK && nvs_commit(sketch) == ESP_OK, "another handle's write");
    check(phase(argv[0], "after-failure"), "a fresh process finds exactly the writes that succeeded");

    // Partitions: only the default one exists, and nothing else aliases it.
    Preferences preferences;
    check(!preferences.begin("nivalo-dev", false, "other"), "a named partition other than nvs is refused");
    nvs_handle_t elsewhere;
    check(nvs_open_from_partition("other", "nivalo-dev", NVS_READWRITE, &elsewhere) == ESP_ERR_NVS_PART_NOT_FOUND,
          "nvs_open_from_partition refuses another partition");
    check(readBoot() == 10U, "the SDK's namespace is untouched");

    // Read-only opens of a namespace that was never created fail, and create nothing.
    check(!preferences.begin("never", true), "a read-only open of a missing namespace fails");
    nvs_handle_t never;
    check(nvs_open("never", NVS_READONLY, &never) == ESP_ERR_NVS_NOT_FOUND, "and it was not created");

    // Every stored type is a key.
    check(preferences.begin("types", false), "open a namespace");
    check(preferences.putULong64("u64", 1ULL << 40) == 8U && preferences.putShort("i16", -2) == 2U &&
              preferences.putChar("i8", -1) == 1U && preferences.putUShort("u16", 2U) == 2U &&
              preferences.putLong64("i64", -3) == 8U,
          "put each type");
    check(preferences.isKey("u64") && preferences.isKey("i16") && preferences.isKey("i8") && preferences.isKey("u16") &&
              preferences.isKey("i64"),
          "isKey finds each type");
    check(preferences.getType("u64") == PT_U64 && preferences.getType("i8") == PT_I8, "getType names the type");
    preferences.end();

    // An erase closes every handle and empties the store, file included.
    check(nvs_flash_erase() == ESP_OK, "erase");
    check(nvs_get_u32(sdk, "boot", &boot) == ESP_ERR_NVS_INVALID_HANDLE, "handles are closed by an erase");
    check(nvs_open("nivalo-dev", NVS_READWRITE, &sdk) == ESP_ERR_NVS_NOT_INITIALIZED, "NVS waits for nvs_flash_init");
    check(nvs_flash_init() == ESP_OK, "init again");
    check(phase(argv[0], "after-erase"), "a fresh process finds an empty store");

    removeFixtures(base);
    if (failures != 0) return 1;
    printf("virtual storage: ok\n");
    return 0;
}
