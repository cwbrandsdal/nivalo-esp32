#include "NivaloNvsProbe.h"

#include <stddef.h>

namespace
{
bool keyAbsent(nvs_handle_t handle, const char *key)
{
    size_t length = 0U;
    return nvs_get_str(handle, key, NULL, &length) == ESP_ERR_NVS_NOT_FOUND;
}
} // namespace

NivaloNvsProbe::~NivaloNvsProbe()
{
    if (_opened)
    {
        nvs_close(_handle);
    }
}

bool NivaloNvsProbe::open(const char *space)
{
    if (!_opened)
    {
        _opened = nvs_open(space, NVS_READONLY, &_handle) == ESP_OK;
    }
    return _opened;
}

bool NivaloNvsProbe::absent(const char *key) const { return _opened && keyAbsent(_handle, key); }

bool NivaloNvsProbe::present(const char *key) const { return _opened && !keyAbsent(_handle, key); }

bool nivaloNvsAbsent(const char *space, const char *key)
{
    nvs_handle_t handle = 0;
    const esp_err_t opened = nvs_open(space, NVS_READONLY, &handle);
    if (opened != ESP_OK)
    {
        return opened == ESP_ERR_NVS_NOT_FOUND;
    }
    const bool absent = keyAbsent(handle, key);
    nvs_close(handle);
    return absent;
}
