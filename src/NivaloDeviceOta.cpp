// OTA install of specs/cloud-mqtt-v1.1.md section 11.4 on Arduino-ESP32 4.0.0 (ESP-IDF 6.1).
//
// The image streams over certificate-validating HTTPS, without redirects, straight into the
// inactive application slot while its SHA-256 and embedded identity are computed; its first 32 bytes
// are written last, once every check accepted it (NivaloStagedImage.h). esp_ota_end() then
// validates the image; the boot partition is only selected later, by the executor's single
// activation call, after the pending record is durable and a fresh clock reading allows it.
// (Update.end() would do both at once, which leaves no room for that ordering.) A job that ends
// without selecting a verified image erases its header again (Platform::discardImage()).

#include "NivaloDevice.h"
#include "NivaloChip.h"
#include "NivaloOtaBegin.h"
#include "NivaloStagedImage.h"
#include "NivaloStation.h"
#include "NivaloTrial.h"
#include "NivaloUpdateCheck.h"

#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <spi_flash_mmap.h>
#include <esp_task_wdt.h>
#include "NivaloSha256.h"
#include "NivaloMemory.h"
#include <new>

namespace
{
static constexpr size_t ChunkBytes = 4096U;
static constexpr unsigned long IdleTimeoutMs = 15000UL;
static constexpr unsigned long ServiceIntervalMs = 250UL;
// HTTP connect and response-header bounds (the TLS handshake bound is NivaloTlsHandshakeTimeoutS).
static constexpr int32_t HttpConnectTimeoutMs = 5000;
static constexpr uint16_t HttpReadTimeoutMs = 8000U;
// An application image header's first byte (ESP_IMAGE_HEADER_MAGIC).
static constexpr uint8_t ImageMagic = 0xE9U;
// Whether the bytes NivaloStagedImageWriter holds back (the image header's start) read back erased: all
// 0xFF as stored, encrypted or not.
bool slotHeaderErased(const esp_partition_t *slot)
{
    uint8_t stored[NivaloStagedImageWriter::BlockBytes];
    if (esp_partition_read_raw(slot, 0, stored, sizeof(stored)) != ESP_OK) return false;
    for (size_t index = 0U; index < sizeof(stored); index++)
        if (stored[index] != 0xFFU) return false;
    return true;
}

// Whether the bootloader would find no image in the slot: its first sector erased, or its first byte, as
// the bootloader reads it (decrypted where flash is encrypted), not the image magic.
bool slotHoldsNoImage(const esp_partition_t *slot)
{
    if (slotHeaderErased(slot)) return true;
    uint8_t magic = ImageMagic;
    return esp_partition_read(slot, 0, &magic, sizeof(magic)) == ESP_OK && magic != ImageMagic;
}

// Erases the slot's first sector, which holds the image header: the bootloader then refuses the slot
// (esp_image_format.c, verify_image_header()) and tries the next one, as after esp_ota_begin()'s erase.
// True when the slot then holds no image. The read-back decides, also after an erase that reported an
// error: one that timed out may still have finished.
bool clearSlot(const esp_partition_t *slot)
{
    (void)esp_partition_erase_range(slot, 0, SPI_FLASH_SEC_SIZE);
    return slotHoldsNoImage(slot);
}

// NivaloStagedImageWriter's write: esp_ota_begin() erased the image's sectors, so blocks go in at their
// offsets (the first one last).
bool writeOtaSlot(void *context, uint32_t offset, const uint8_t *data, size_t size)
{
    return esp_ota_write_with_offset(*static_cast<esp_ota_handle_t *>(context), data, size, offset) == ESP_OK;
}

// An open update (esp_ota_begin()), given back on every return unless it was ended: esp_ota_end() gives it back
// whatever it returns. esp_ota_abort() only forgets the handle, so it may come after a slot was cleared.
class OpenUpdate
{
public:
    explicit OpenUpdate(esp_ota_handle_t opened) : handle(opened) {}
    OpenUpdate(const OpenUpdate &) = delete;
    OpenUpdate &operator=(const OpenUpdate &) = delete;
    ~OpenUpdate()
    {
        if (!_ended) (void)esp_ota_abort(handle);
    }
    esp_err_t end()
    {
        _ended = true;
        return esp_ota_end(handle);
    }
    esp_ota_handle_t handle;

private:
    bool _ended = false;
};

// The download's HTTP client, ended once: by close(), or on any return.
class OpenDownload
{
public:
    explicit OpenDownload(HTTPClient &http) : _http(http) {}
    OpenDownload(const OpenDownload &) = delete;
    OpenDownload &operator=(const OpenDownload &) = delete;
    ~OpenDownload() { close(); }
    void close()
    {
        if (_closed) return;
        _http.end();
        _closed = true;
    }

private:
    HTTPClient &_http;
    bool _closed = false;
};
} // namespace

// Serial console lines only: nothing below changes what the device decides or does, and with
// these lines filtered out (or logging off) nothing below runs at all. The lines are only queued.
void NivaloDevice::reportOtaAck(const NivaloAck &ack)
{
    if (ack.operationClass != NIVALO_OPERATION_OTA || !_log.enabled(NIVALO_LOG_WARNING))
    {
        return;
    }
    const NivaloResult &result = ack.result;
    const bool current = ack.seq == _working.seq && strcmp(ack.id, _working.id) == 0;
    if (result.status == NIVALO_ACK_ACCEPTED)
    {
        if (ack.seq == _otaAcceptedSeq)
        {
            return;
        }
        _otaAcceptedSeq = ack.seq;
        if (current)
        {
            _log.line(NIVALO_LOG_INFO, "OTA: update accepted: security version %lu, %lu KB; downloading",
                      (unsigned long)_working.manifest.securityVersion,
                      (unsigned long)((_working.manifest.sizeBytes + 1023U) / 1024U));
        }
        return;
    }
    // Duplicates and replays of older jobs are protocol housekeeping; a terminal result is
    // republished after every birth and heartbeat but reported once.
    if (result.status == NIVALO_ACK_RUNNING || result.code == NIVALO_CODE_REPLAY_SUPPRESSED ||
        result.code == NIVALO_CODE_ID_CONFLICT || ack.seq == _otaReportedSeq)
    {
        return;
    }
    _otaReportedSeq = ack.seq;
    if (result.status == NIVALO_ACK_SUCCEEDED)
    {
        _log.line(NIVALO_LOG_INFO, "OTA: update installed and confirmed");
        return;
    }
    const bool accepted = ack.seq == _otaAcceptedSeq;
    char reason[160];
    switch (result.code)
    {
    case NIVALO_CODE_OTA_REJECTED:
        if (accepted || !current)
        {
            // What happened to the download, when it failed.
            const char *message = otaMessageFor(ack);
            snprintf(reason, sizeof(reason), "%s", message != NULL ? message : "the image was rejected (see above)");
            break;
        }
        // Not accepted: a precheck refused it; the executor kept which one (no second verification).
        switch (_executor.lastOtaPrecheck())
        {
        case NIVALO_OTA_PRECHECK_KEY:
            snprintf(reason, sizeof(reason), "it is signed with key \"%s\", which this firmware does not trust",
                     _working.keyId);
            break;
        case NIVALO_OTA_PRECHECK_SIGNATURE:
            snprintf(reason, sizeof(reason), "its signature does not verify");
            break;
        case NIVALO_OTA_PRECHECK_PRODUCT:
            snprintf(reason, sizeof(reason), "it is for product %s, not this firmware's %s",
                     _working.manifest.productId, _ota.productId[0] != '\0' ? _ota.productId : "(none)");
            break;
        case NIVALO_OTA_PRECHECK_SECURITY_VERSION:
            if (!_ota.floorReadable)
                snprintf(reason, sizeof(reason), "the installed security version record cannot be read");
            else
                snprintf(reason, sizeof(reason), "security version %lu is not higher than the installed %lu",
                         (unsigned long)_working.manifest.securityVersion,
                         (unsigned long)(_ota.runningSecurityVersion > _ota.committedFloor ? _ota.runningSecurityVersion
                                                                                           : _ota.committedFloor));
            break;
        case NIVALO_OTA_PRECHECK_SIZE:
            snprintf(reason, sizeof(reason),
                     "this board's update slot is too small for firmware built with this SDK (%lu bytes, the slot "
                     "holds %lu); install it once over USB",
                     (unsigned long)_working.manifest.sizeBytes, (unsigned long)_ota.maxImageBytes);
            break;
        case NIVALO_OTA_PRECHECK_ORIGIN:
        {
            // The configured origin's host only; the download URL (signed) is never shown.
            char host[96];
            nivaloUrlHost(_ota.apiOrigin, host, sizeof(host));
            snprintf(reason, sizeof(reason), "the download is not on %s",
                     host[0] != '\0' ? host : "a configured API origin");
            break;
        }
        case NIVALO_OTA_PRECHECK_ENVIRONMENT:
        {
            char host[96];
            nivaloUrlHost(_ota.environmentOrigin, host, sizeof(host));
            snprintf(reason, sizeof(reason), "this %s build downloads updates only from %s",
                     nivaloBuildIsProduction() ? "production" : "staging", host);
            break;
        }
        case NIVALO_OTA_PRECHECK_BOOT_RECORD:
            snprintf(reason, sizeof(reason), "this board runs from a slot its boot record doesn't name, so a failed "
                                             "update couldn't go back; install the firmware once over USB");
            break;
        default:
            snprintf(reason, sizeof(reason), "the update was rejected");
            break;
        }
        break;
    case NIVALO_CODE_EXPIRED:
        snprintf(reason, sizeof(reason), "it expired before it could be installed");
        break;
    case NIVALO_CODE_CLOCK_UNSYNCED:
        snprintf(reason, sizeof(reason), "the clock is not valid");
        break;
    case NIVALO_CODE_STORAGE_ERROR:
        snprintf(reason, sizeof(reason), "the update record could not be stored");
        break;
    case NIVALO_CODE_INVALID_COMMAND:
        snprintf(reason, sizeof(reason), "the update message is invalid");
        break;
    case NIVALO_CODE_EXECUTION_UNKNOWN:
        snprintf(reason, sizeof(reason), "whether the new image runs could not be confirmed");
        break;
    default:
        snprintf(reason, sizeof(reason), "%s", nivaloAckCodeName(result.code));
        break;
    }
    _log.line(NIVALO_LOG_WARNING, "OTA: update %s: %s",
              result.status == NIVALO_ACK_INDETERMINATE ? "unconfirmed" : (accepted ? "failed" : "refused"), reason);
}

NivaloDownloadOutcome NivaloDevice::downloadFirmware(const NivaloOtaManifest &manifest, const char *url,
                                                     NivaloDownloadFailure *why, int *httpStatus)
{
    _otaTarget = NULL;
    _otaStaged = NULL;
    *why = NIVALO_DOWNLOAD_FAILURE_SLOT;
    *httpStatus = 0;
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (target == NULL || target->size < manifest.sizeBytes)
    {
        _log.line(NIVALO_LOG_WARNING, "OTA: this board's update slot is too small for firmware built with this SDK; "
                                      "install it once over USB");
        return NIVALO_DOWNLOAD_REJECTED;
    }
    // On a measured layout the update goes only to its other OTA slot (NivaloLayout.h). Whether the image
    // needs one (a chip-target recipe's) is known once it is downloaded, below.
    if (!nivaloLayoutAllowsUpdate(_layout, false, nivaloAppPartition(esp_ota_get_running_partition()), nivaloAppPartition(target)))
    {
        _log.line(NIVALO_LOG_WARNING, "OTA: the update slot is not the other slot of this board's layout");
        return NIVALO_DOWNLOAD_REJECTED;
    }

    // TLS starts only under the shared clock's validity, while the image could still be activated, and with an
    // address on the station: without one the name lookup alone would block this task for about 14 s, so the try
    // fails at once, as one without a connection, and the next comes after its wait. Asked before the slot is
    // erased (the claim and its ACK may have taken a while) and again after it.
    auto mayConnect = [&](NivaloDownloadOutcome *refused) -> bool {
        if (!_executor.deadlinePermits())
        {
            _log.line(NIVALO_LOG_WARNING, "OTA: download not started (the update expired or the clock is not valid)");
            *refused = NIVALO_DOWNLOAD_ABORTED;
            return false;
        }
        if (!nivaloStationUp())
        {
            _log.line(NIVALO_LOG_WARNING, "OTA: Wi-Fi is down");
            *why = NIVALO_DOWNLOAD_FAILURE_CONNECTION;
            *refused = NIVALO_DOWNLOAD_REJECTED;
            return false;
        }
        return true;
    };
    NivaloDownloadOutcome refused = NIVALO_DOWNLOAD_REJECTED;
    if (!mayConnect(&refused)) return refused;

    // The slot is erased (esp_ota_begin(), about six seconds) before the connection opens: with it open meanwhile,
    // what the server sent and whatever else arrived would wait in the heap. What a GET refused after it costs is
    // the slot's old image, which nothing starts any more: no update begins on trial (NivaloExecutor.h).
    esp_ota_handle_t opened = 0;
    // A begin that fails after handing out its handle (a failed erase) is aborted, so the next update can begin.
    const size_t size = manifest.sizeBytes;
    esp_err_t began = ESP_FAIL;
    feedWatchdog();
    if (!nivaloOtaBegin(
            &opened,
            [target, size, &began](esp_ota_handle_t *handle) {
                began = esp_ota_begin(target, size, handle);
                return began == ESP_OK;
            },
            [](esp_ota_handle_t handle) { return esp_ota_abort(handle); }))
    {
        // No memory for its entry comes before anything is erased: worth another try. Any other error is the slot's.
        if (began == ESP_ERR_NO_MEM)
        {
            _log.line(NIVALO_LOG_WARNING, "OTA: no memory to prepare the update slot");
            *why = NIVALO_DOWNLOAD_FAILURE_MEMORY;
            return NIVALO_DOWNLOAD_REJECTED;
        }
        _log.line(NIVALO_LOG_WARNING, "OTA: the update slot could not be prepared");
        return NIVALO_DOWNLOAD_REJECTED;
    }
    feedWatchdog();
    OpenUpdate update(opened);
    // The image's first 32 bytes are written last, once every check below accepted it (NivaloStagedImage.h):
    // until then the slot holds nothing the bootloader could start. That rests on esp_ota_begin()'s erase,
    // so it is read back first: a flash driver can report an erase it didn't do, and an old image's header
    // left there would make the slot startable again once the body is written.
    if (!slotHeaderErased(target))
    {
        _log.line(NIVALO_LOG_WARNING, "OTA: the update slot could not be prepared (its first bytes aren't erased)");
        return NIVALO_DOWNLOAD_REJECTED;
    }
    if (!mayConnect(&refused)) return refused;

    WiFiClientSecure tls;
    tls.setCACert(_apiCaCertificate != NULL ? _apiCaCertificate : NivaloConnection::defaultCaCertificate());
    tls.setHandshakeTimeout(_tlsHandshakeTimeoutS);
    HTTPClient http;
    OpenDownload download(http);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.setReuse(false);
    http.setConnectTimeout(HttpConnectTimeoutMs);
    http.setTimeout(HttpReadTimeoutMs);
    if (!http.begin(tls, url))
    {
        _log.line(NIVALO_LOG_WARNING, "OTA: the download URL could not be used");
        *why = NIVALO_DOWNLOAD_FAILURE_REFUSED;
        return NIVALO_DOWNLOAD_REJECTED;
    }
    // GET blocks for DNS, connect, handshake and the response headers, each bounded. What is free before it, and
    // whether memory runs out while it connects (NivaloMemory.h).
    NivaloMemoryWatch memoryWatch;
    memoryWatch.start();
    feedWatchdog();
    const int status = http.GET();
    feedWatchdog();
    const int contentLength = http.getSize();
    // An exact Content-Length is required: a chunked body would be read with its framing.
    if (status != HTTP_CODE_OK || contentLength < 0 || (uint32_t)contentLength != manifest.sizeBytes)
    {
        // No connection (DNS, TCP, TLS) and a server error are worth another try; any other answer isn't. A
        // connection whose TLS failed for want of memory is that, and is tried again too. This try's own client:
        // its error is this connection's, or none before TLS began.
        char tlsText[2];
        const bool shortOfMemory =
            status < 0 && nivaloTlsShortOfMemory(tls.lastError(tlsText, sizeof(tlsText)), memoryWatch.ranOut());
        *why = shortOfMemory                    ? NIVALO_DOWNLOAD_FAILURE_MEMORY
               : status < 0                     ? NIVALO_DOWNLOAD_FAILURE_CONNECTION
               : status >= 500 && status <= 599 ? NIVALO_DOWNLOAD_FAILURE_SERVER
               : status != HTTP_CODE_OK         ? NIVALO_DOWNLOAD_FAILURE_REFUSED
                                                : NIVALO_DOWNLOAD_FAILURE_IMAGE;
        *httpStatus = status > 0 ? status : 0;
        if (shortOfMemory)
        {
            char shortage[160];
            nivaloDescribeMemoryShortage(shortage, sizeof(shortage), "download the update", memoryWatch.freeBytes());
            _log.line(NIVALO_LOG_WARNING, "OTA: %s", shortage);
        }
        // Only when the line is wanted: errorToString() builds a String.
        else if (status < 0 && _log.enabled(NIVALO_LOG_WARNING))
            _log.line(NIVALO_LOG_WARNING, "OTA: download failed: %s", HTTPClient::errorToString(status).c_str());
        else if (status != HTTP_CODE_OK)
            _log.line(NIVALO_LOG_WARNING, "OTA: download refused (HTTP %d)", status);
        else
            _log.line(NIVALO_LOG_WARNING, "OTA: download refused: %d bytes offered, %lu signed", contentLength,
                      (unsigned long)manifest.sizeBytes);
        return NIVALO_DOWNLOAD_REJECTED;
    }

    uint8_t *chunk = new (std::nothrow) uint8_t[ChunkBytes];
    if (chunk == NULL)
    {
        _log.line(NIVALO_LOG_WARNING, "OTA: no memory for the download");
        *why = NIVALO_DOWNLOAD_FAILURE_MEMORY;
        return NIVALO_DOWNLOAD_REJECTED;
    }
    NivaloStagedImageWriter staged(writeOtaSlot, &update.handle);

    NivaloSha256 sha;
    NivaloImageDescriptorScanner scanner;
    // The transfer (NivaloImageTransfer) on this board: the HTTP stream, the digest, the scanner and the slot, and
    // the board's service between chunks.
    class Port : public NivaloImageTransfer::Port
    {
    public:
        Port(NivaloDevice &device, HTTPClient &http, NivaloSha256 &sha, NivaloStagedImageWriter &staged,
             NivaloImageDescriptorScanner &scanner, uint32_t sizeBytes)
            : _device(device), _http(http), _stream(http.getStreamPtr()), _sha(sha), _staged(staged),
              _scanner(scanner), _sizeBytes(sizeBytes)
        {
        }
        int available() override
        {
            if (_stream == NULL) return -1;
            const int ready = _stream->available();
            if (ready > 0) return ready;
            return _http.connected() ? 0 : -1;
        }
        int read(uint8_t *data, size_t length) override { return _stream->readBytes(data, length); }
        bool write(const uint8_t *data, size_t length) override
        {
            if (!_sha.update(data, length) || !_staged.append(data, length)) return false;
            _scanner.update(data, length);
            return true;
        }
        bool forThisChip(const uint8_t header[16]) override
        {
            return nivaloImageHeaderForChip(header, 16U, (uint16_t)CONFIG_IDF_FIRMWARE_CHIP_ID);
        }
        bool service() override
        {
            // Keep presence and the board's own work going during the download.
            _device.serviceWhileBusy();
            return _device._executor.deadlinePermits();
        }
        uint32_t nowMs() override { return (uint32_t)millis(); }
        void idle() override { delay(5); }
        void progress(uint32_t received) override
        {
            // In quarters (25, 50, 75 %); the end is the "verified" line.
            if (!_device._log.enabled(NIVALO_LOG_INFO)) return;
            const uint32_t quarters = (uint32_t)(((uint64_t)received * 4U) / _sizeBytes);
            if (quarters > _quarters && quarters < 4U)
            {
                _quarters = quarters;
                _device._log.line(NIVALO_LOG_INFO, "OTA: downloaded %lu%%", (unsigned long)(quarters * 25U));
            }
        }

    private:
        NivaloDevice &_device;
        HTTPClient &_http;
        WiFiClient *_stream;
        NivaloSha256 &_sha;
        NivaloStagedImageWriter &_staged;
        NivaloImageDescriptorScanner &_scanner;
        uint32_t _sizeBytes;
        uint32_t _quarters = 0U;
    };
    Port port(*this, http, sha, staged, scanner, manifest.sizeBytes);
    const NivaloImageTransfer::Result transfer =
        NivaloImageTransfer::run(port, manifest.sizeBytes, chunk, ChunkBytes, IdleTimeoutMs, ServiceIntervalMs);
    // Each cause as the transfer set it; the slot's own last steps after it, and the image's checks last.
    NivaloDownloadFailure cause = transfer.why;
    uint8_t digest[32];
    bool ok = transfer.complete();
    if (ok && !(staged.finish() && sha.finish(digest)))
    {
        ok = false;
        cause = NIVALO_DOWNLOAD_FAILURE_SLOT;
    }
    delete[] chunk;
    download.close();

    char digestHex[65] = {0};
    if (ok)
    {
        nivaloHexEncode(digest, sizeof(digest), digestHex);
    }
    NivaloImageIdentity embedded;
    if (ok && !(strcmp(digestHex, manifest.sha256) == 0 && scanner.identity(&embedded) &&
                strcmp(embedded.productId, manifest.productId) == 0 &&
                embedded.securityVersion == manifest.securityVersion))
    {
        ok = false;
        cause = NIVALO_DOWNLOAD_FAILURE_IMAGE;
    }
    if (!ok)
    {
        if (transfer.aborted)
        {
            _log.line(NIVALO_LOG_WARNING, "OTA: download stopped (the update expired or the clock became invalid)");
            return NIVALO_DOWNLOAD_ABORTED;
        }
        *why = cause;
        if (transfer.otherChip)
            _log.line(NIVALO_LOG_WARNING, "OTA: image rejected: it is not an image for this chip (%s)", CONFIG_IDF_TARGET);
        else if (cause == NIVALO_DOWNLOAD_FAILURE_TRANSFER)
            _log.line(NIVALO_LOG_WARNING, "OTA: download interrupted at %lu%%",
                      (unsigned long)(((uint64_t)transfer.received * 100U) / manifest.sizeBytes));
        else if (cause == NIVALO_DOWNLOAD_FAILURE_SLOT)
            _log.line(NIVALO_LOG_WARNING, "OTA: the image could not be written to the update slot");
        else
            _log.line(NIVALO_LOG_WARNING,
                      "OTA: image rejected: its size, SHA-256 or embedded identity does not match the signed update");
        return NIVALO_DOWNLOAD_REJECTED;
    }
    // Its descriptor extension decides the rest (NivaloUpdateCheck.h): an invalid one refuses it, a
    // chip-target recipe's image installs only on this chip, not on octal flash, and on the layout it
    // was built for, measured at boot, and any other image is a legacy (board-pack) update. Decided on
    // the streamed bytes, while the slot's first bytes are still held back.
    char profile[33] = {0};
    bool portable = false;
    const char *chip = nivaloRunningChipTarget();
    const NivaloUpdateCheck decision = nivaloCheckUpdate(scanner, chip, nivaloRunningOnOctalFlash(), _layout,
                                                         nivaloAppPartition(esp_ota_get_running_partition()),
                                                         nivaloAppPartition(target), profile, portable, _offersTrial);
    if (decision != NIVALO_UPDATE_ALLOWED) *why = NIVALO_DOWNLOAD_FAILURE_IMAGE;
    switch (decision)
    {
    case NIVALO_UPDATE_ALLOWED:
        break;
    case NIVALO_UPDATE_INVALID_EXTENSION:
        _log.line(NIVALO_LOG_WARNING, "OTA: image rejected: its image descriptor's extension is invalid, cut off or of "
                                      "a version this SDK doesn't know");
        return NIVALO_DOWNLOAD_REJECTED;
    case NIVALO_UPDATE_OTHER_CHIP:
        _log.line(NIVALO_LOG_WARNING, "OTA: image rejected: it was built for %s, not this %s", profile,
                  chip != NULL ? chip : "chip");
        return NIVALO_DOWNLOAD_REJECTED;
    case NIVALO_UPDATE_OCTAL_FLASH:
        _log.line(NIVALO_LOG_WARNING, "OTA: image rejected: it is the %s chip target's image, which drives flash in "
                                      "DIO, and this board's flash is octal",
                  profile);
        return NIVALO_DOWNLOAD_REJECTED;
    case NIVALO_UPDATE_NO_TRIAL:
        _log.line(NIVALO_LOG_WARNING, "OTA: image rejected: it doesn't handle updates on trial, which this board offers "
                                      "(an image of an SDK from before v1.2 would keep itself, whatever it does)");
        return NIVALO_DOWNLOAD_REJECTED;
    case NIVALO_UPDATE_OUTSIDE_LAYOUT:
        if (portable)
            _log.line(NIVALO_LOG_WARNING, "OTA: image rejected: it is built for the %s layout, which this board's flash "
                                          "wasn't measured to have; install it over USB",
                      nivaloPortableLayout()->id);
        else
            _log.line(NIVALO_LOG_WARNING, "OTA: image rejected: the update slot is not the other slot of this board's "
                                          "layout");
        return NIVALO_DOWNLOAD_REJECTED;
    }
    // Accepted: its first block makes the slot an image, which ESP-IDF validates; nothing is selected.
    // From here a failure may leave an image the bootloader could start (a header write that timed out
    // after programming; a validation that failed only because the running app couldn't map the image).
    // It is a definite refusal only once the slot's first sector is erased and reads back as no image;
    // otherwise the outcome is uncertain (NivaloExecutor.h).
    auto clearReleased = [&](const char *why) -> NivaloDownloadOutcome {
        _log.line(NIVALO_LOG_WARNING, "OTA: %s", why);
        if (clearSlot(target)) return NIVALO_DOWNLOAD_REJECTED;
        _log.line(NIVALO_LOG_WARNING, "OTA: the update slot could not be cleared; it may hold the image");
        return NIVALO_DOWNLOAD_UNCERTAIN;
    };
    if (!staged.release()) return clearReleased("the image's first bytes could not be written");
    if (update.end() != ESP_OK)
    {
        *why = NIVALO_DOWNLOAD_FAILURE_IMAGE;
        return clearReleased("image validation failed");
    }
    _otaTarget = target;
    _otaStaged = target;
    _otaTargetPortable = portable;
    _log.line(NIVALO_LOG_INFO, "OTA: image downloaded and verified");
    *why = NIVALO_DOWNLOAD_FAILURE_NONE;
    return NIVALO_DOWNLOAD_VERIFIED;
}

NivaloDownloadOutcome NivaloDevice::Platform::downloadImage(const NivaloOperation &operation, uint32_t token)
{
    // Alone (NivaloOtaDownload.h): serviceDownload() ends the connection once the acceptance has reached the broker,
    // runs the tries and completes the download with token.
    _device._downloadManifest = operation.manifest;
    memcpy(_device._downloadUrl, operation.url, sizeof(_device._downloadUrl));
    _device._downloadUrl[sizeof(_device._downloadUrl) - 1U] = '\0';
    _device._downloadSeq = operation.seq;
    _device._otaMessage[0] = '\0';
    _device._download.start(token, (uint32_t)(_device.monotonicUs() / 1000LL));
    return NIVALO_DOWNLOAD_PENDING;
}

// Each pass while an update downloads: the steps of NivaloOtaDownload, the tries themselves on this task.
void NivaloDevice::serviceDownload()
{
    if (!_download.active())
    {
        return;
    }
    // The download's steps on this board (NivaloOtaDownload::pass()).
    class Host : public NivaloOtaDownload::Host
    {
    public:
        explicit Host(NivaloDevice &device) : _device(device) {}
        uint32_t nowMs() override { return (uint32_t)(_device.monotonicUs() / 1000LL); }
        void sendPing() override { (void)_device._connection.sendPing(); }
        void endConnection() override { _device.endForDownload(); }
        NivaloDownloadOutcome tryOnce(NivaloDownloadFailure *why, int *httpStatus) override
        {
            return _device.downloadFirmware(_device._downloadManifest, _device._downloadUrl, why, httpStatus);
        }
        void worked(uint32_t nowMs) override { _device._sleep.workSeen((int64_t)nowMs); }
        void retrying(NivaloDownloadFailure why, uint32_t waitMs) override
        {
            _device._log.line(NIVALO_LOG_WARNING, "OTA: download failed (%s), trying again in %lu s",
                              NivaloOtaDownload::describe(why), (unsigned long)(waitMs / 1000U));
        }
        void complete(uint32_t token, NivaloDownloadOutcome outcome, const char *message) override
        {
            // The connection comes back (a verified image restarts the board first); the result goes out on it,
            // with what happened to the download.
            if (message[0] != '\0')
            {
                memcpy(_device._otaMessage, message, sizeof(_device._otaMessage));
                _device._otaMessageSeq = _device._downloadSeq;
            }
            _device._connection.hold(false);
            (void)_device._executor.completeDownload(token, outcome);
        }

    private:
        NivaloDevice &_device;
    };
    Host host(*this);
    // A fresh reading against the update's deadline only when a try is due or waited for.
    const bool permitted = !_download.away() || _executor.deadlinePermits();
    _download.pass(host, _acks.count() == 0U, (uint32_t)_connection.lastInboundMs(), permitted);
}

// The connection ends for the download: a graceful `end` (section 8.1), DISCONNECT, which gives the TLS client's
// memory back, and no new connection until the download is over. The session is the same: the connection that
// comes back afterwards is the next of this boot.
void NivaloDevice::endForDownload()
{
    _log.line(NIVALO_LOG_INFO, "OTA: ending the MQTT connection for the download");
    // What the connection agreed and asked ends with it, as at every end: the poller, a sleep poll or grant, the
    // trial's connection.
    connectionEnded();
    bool ended = false;
    if (_connection.connected() && clockValid())
    {
        // No backBy: a busy board names none (section 8.5).
        char payload[NivaloEndPayloadCapacity];
        const size_t length = nivaloEndPayload(_epoch, true, payload, sizeof(payload));
        ended = length > 0U && publishEnvelope(_topics.availability(), payload, length, NULL, NULL, true);
    }
    if (ended)
    {
        _connection.disconnect();
    }
    else
    {
        // Without the end, closing the transport lets the broker publish the prebuilt Will.
        _connection.drop();
    }
    // What only a connection needs goes back too: the packet buffer, the stored readings' batch buffer.
    _connection.hold(true);
    _spool.idle();
    _sessionMonitor.markLost();
    const NivaloMemory memory = nivaloMemory();
    _log.line(NIVALO_LOG_INFO, "OTA: downloading alone: %lu bytes free, largest block %lu",
              (unsigned long)memory.freeBytes, (unsigned long)memory.largestBlockBytes);
    _log.pump();
}

const char *NivaloDevice::otaMessageFor(const NivaloAck &ack) const
{
    if (ack.operationClass != NIVALO_OPERATION_OTA || ack.seq != _otaMessageSeq || _otaMessage[0] == '\0' ||
        ack.result.status == NIVALO_ACK_ACCEPTED || ack.result.status == NIVALO_ACK_RUNNING)
    {
        return NULL;
    }
    return _otaMessage;
}

NivaloActivationOutcome NivaloDevice::Platform::activateImage()
{
    const esp_partition_t *target = _device._otaTarget;
    _device._otaTarget = NULL;
    if (target == NULL)
    {
        return NIVALO_ACTIVATION_REJECTED;
    }
    // Checked again right before it is selected: the slot is still the layout's other one, and a
    // chip-target recipe's image still has its layout.
    if (!nivaloLayoutAllowsUpdate(_device._layout, _device._otaTargetPortable,
                                  nivaloAppPartition(esp_ota_get_running_partition()), nivaloAppPartition(target)))
    {
        _device._log.line(NIVALO_LOG_WARNING, "OTA: the update slot is not the other slot of this board's layout; keeping the current firmware");
        return NIVALO_ACTIVATION_REJECTED;
    }
    const esp_err_t result = esp_ota_set_boot_partition(target);
    if (result == ESP_OK)
    {
        _device._log.line(NIVALO_LOG_INFO, "OTA: new image selected; restarting");
        // Hands Serial what it takes now, so the lines can go out during the shutdown before the
        // restart; nothing waits for it.
        _device._log.pump();
        return NIVALO_ACTIVATION_SELECTED;
    }
    // Validation and argument errors happen before otadata is touched: definitely not selected.
    // Anything else (a flash erase or write error in otadata) may have selected it.
    if (result == ESP_ERR_OTA_VALIDATE_FAILED || result == ESP_ERR_INVALID_ARG || result == ESP_ERR_NOT_FOUND)
    {
        _device._log.line(NIVALO_LOG_WARNING, "OTA: the new image could not be selected; keeping the current firmware");
        return NIVALO_ACTIVATION_REJECTED;
    }
    _device._log.line(NIVALO_LOG_WARNING,
                      "OTA: selecting the new image may have failed; restarting to find out which image runs");
    _device._log.pump();
    return NIVALO_ACTIVATION_UNCERTAIN;
}

bool NivaloDevice::Platform::discardImage()
{
    // The job ends with its verified image unselected (NivaloExecutor.h): it must not stay in the slot,
    // where a bootloader fallback could start it later. Called once, before the result is stored.
    const esp_partition_t *slot = _device._otaStaged;
    _device._otaStaged = NULL;
    _device._otaTarget = NULL;
    const esp_partition_t *running = esp_ota_get_running_partition();
    // esp_ota_begin() never accepts the running slot, so it can't be this one; the check keeps it so.
    if (slot == NULL || running == NULL || slot->address == running->address)
    {
        _device._log.line(NIVALO_LOG_WARNING, "OTA: the update slot is not known, so it may still hold the image");
        return false;
    }
    if (clearSlot(slot))
    {
        _device._log.line(NIVALO_LOG_INFO, "OTA: the downloaded image was removed from the update slot");
        return true;
    }
    _device._log.line(NIVALO_LOG_WARNING, "OTA: the update slot could not be cleared; it may hold the image");
    return false;
}

bool NivaloDevice::Platform::hashRunningSlot(uint32_t sizeBytes, char sha256Hex[65])
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running != NULL && (sizeBytes == 0U || sizeBytes > running->size))
    {
        // Not the image running: an answer, so it isn't hashed again.
        sha256Hex[0] = '\0';
        return true;
    }
    return hashSlot(running, sizeBytes, sha256Hex);
}

bool NivaloDevice::Platform::hashSlot(const esp_partition_t *slot, uint32_t sizeBytes, char sha256Hex[65])
{
    if (slot == NULL || sizeBytes == 0U || sizeBytes > slot->size)
    {
        return false;
    }
    uint8_t *chunk = new (std::nothrow) uint8_t[ChunkBytes];
    if (chunk == NULL)
    {
        return false;
    }
    NivaloSha256 sha;
    bool ok = true;
    // Only the signed sizeBytes; the rest of the slot is padding.
    for (uint32_t offset = 0U; ok && offset < sizeBytes;)
    {
        const size_t count = min((size_t)ChunkBytes, (size_t)(sizeBytes - offset));
        ok = esp_partition_read(slot, offset, chunk, count) == ESP_OK &&
             sha.update(chunk, count);
        offset += (uint32_t)count;
        _device.feedWatchdog();
    }
    uint8_t digest[32];
    ok = ok && sha.finish(digest);
    delete[] chunk;
    if (ok)
    {
        nivaloHexEncode(digest, sizeof(digest), sha256Hex);
    }
    return ok;
}

void NivaloDevice::Platform::restart()
{
    // After the sketch heard RESTARTING: what it was told is kept goes to flash, then the end.
    _device.closeForRestart();
    _device.shutdown();
    delay(200);
    ESP.restart();
}

void NivaloDevice::closeForRestart()
{
    // A report that passed the closing check right before the close has these 100 ms to land.
    nivaloCloseAndKeep(_closing, [this]() { settleReadings(); }, []() { delay(100); });
}

// --- Updates on trial (section 11.5; the chip's side is NivaloTrial.cpp) ---------------------------------------

NivaloImageState NivaloDevice::Platform::runningImageState()
{
    return nivaloTrialImageState();
}

bool NivaloDevice::Platform::markRunningValid()
{
    if (!nivaloTrialMarkValid())
    {
        _device._log.line(NIVALO_LOG_WARNING, "update: the new version couldn't be marked valid, or the mark couldn't be "
                                              "read back; restarting, and the next start decides");
        return false;
    }
    // Kept: from here the catalog is stored and published as at any start, and sets are taken.
    _device._store.holdCatalog(false);
    if (_device._settings != NULL)
    {
        _device._settings->hold(false);
    }
    _device._log.line(NIVALO_LOG_INFO, "update: the new version passed its trial and is kept");
    return true;
}

bool NivaloDevice::Platform::trialStillOpen()
{
    return _device._trialGuard.stillOpen(_device.monotonicUs() / 1000LL, _device._connection.connected());
}

bool NivaloDevice::Platform::checkStorage()
{
    return _device._store.checkWrite();
}

NivaloStoreRead NivaloDevice::Platform::readJournal(NivaloJournal *journal)
{
    return _device._store.loadJournal(journal);
}

bool NivaloDevice::Platform::bootRecordNamesRunning()
{
    return nivaloTrialBootRecordNamesRunning();
}

void NivaloDevice::Platform::goBack()
{
    _device._log.line(NIVALO_LOG_WARNING, "update: the new version failed its trial; going back to the previous one");
    _device.closeForRestart();
    _device.shutdown();
    delay(200);
    nivaloTrialGoBack();
}

bool NivaloDevice::Platform::otherSlotRejected(const NivaloPendingRecord &pending)
{
    // The boot loader's mark first: hashing the slot takes a second or two.
    const esp_partition_t *slot = nivaloTrialRejectedSlot();
    char digest[65] = {0};
    return slot != NULL && hashSlot(slot, pending.sizeBytes, digest) && strcmp(digest, pending.sha256) == 0;
}

NivaloStoreRead NivaloDevice::Platform::readTrialReason(uint32_t *commandSeq, uint8_t *reason)
{
    return _device._store.loadTrialReason(commandSeq, reason);
}

bool NivaloDevice::Platform::writeTrialReason(uint32_t commandSeq, uint8_t reason)
{
    return _device._store.writeTrialReason(commandSeq, reason);
}

bool NivaloDevice::Platform::clearTrialReason()
{
    return _device._store.clearTrialReason();
}

uint8_t NivaloDevice::Platform::lastResetReason()
{
    return nivaloTrialResetReason();
}
