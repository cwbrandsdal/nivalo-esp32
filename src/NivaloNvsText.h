#ifndef NIVALO_NVS_TEXT_H
#define NIVALO_NVS_TEXT_H

// String records read with the native NVS API. Preferences::getString() logs an error for every key
// that does not exist (a normal state on an erased or an ordinarily claimed board) and returns its
// default for a read that failed, so a failure looks like an absent key. These reads do neither:
// only ESP_ERR_NVS_NOT_FOUND, of the namespace or of the key, is NIVALO_STORE_MISSING; every other
// failure is NIVALO_STORE_UNREADABLE. They never write, so a record that could not be read stays as
// it is for a later read.

#include <nvs.h>
#include <stddef.h>

#include "NivaloJournal.h"

// Receives the value (text[length] is the terminating NUL) in a buffer that is wiped and freed
// when it returns. false means it could not keep the value (no memory): the read is UNREADABLE.
typedef bool (*NivaloNvsTextSink)(const char *text, size_t length, void *context);

// On an open handle.
NivaloStoreRead nivaloReadNvsText(nvs_handle_t handle, const char *key, NivaloNvsTextSink sink, void *context);
// In a namespace opened read-only for this one read (absent until something was written to it).
NivaloStoreRead nivaloReadNvsTextIn(const char *space, const char *key, NivaloNvsTextSink sink, void *context);

// A record that is superseded by overwriting it with tombstone (NULL: it has none). MISSING when
// absent or the tombstone, OK when parse accepts the text, CORRUPT when it does not, UNREADABLE
// when the read failed. parse is not called for a tombstone.
typedef bool (*NivaloNvsRecordParser)(const char *text, size_t length, void *context);

NivaloStoreRead nivaloLoadNvsRecord(nvs_handle_t handle, const char *key, const char *tombstone,
                                    NivaloNvsRecordParser parse, void *context);

#endif
