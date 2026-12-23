// An update's download, alone (NivaloOtaDownload.h, #172): what can misfire.
// - A failed first try followed by a good one installs the image.
// - A wrong image, or a refusal (HTTP 4xx), is never tried again.
// - The tries stop at the update's deadline, also in a wait.
// - Four tries at most, 5, 15 and 45 s apart; then the result says what failed.
// - Every download ends in exactly one COMPLETE, so its result is always reported; the connection ends only after the
//   acceptance has reached the broker, or after ConfirmMs.
#include <NivaloOtaDownload.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace
{
int failures = 0;
int checked = 0;
std::string context;

#define CHECK(condition, what)                                                                                     \
    do                                                                                                             \
    {                                                                                                              \
        if (!(condition))                                                                                          \
        {                                                                                                          \
            failures++;                                                                                            \
            std::fprintf(stderr, "%s:%d: [%s] %s -- %s\n", __FILE__, __LINE__, context.c_str(), #condition, what); \
        }                                                                                                          \
    } while (0)

// Started, the acceptance out and its ping answered, the connection ended: the first try is due.
void toFirstTry(NivaloOtaDownload &download, uint32_t &now)
{
    download.start(7U, now);
    CHECK(download.next(now, false, 0U, true) == NivaloOtaDownload::NOTHING, "waits for the acceptance to leave");
    CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::SEND_PING, "a ping behind the acceptance");
    now += 100U;
    CHECK(download.next(now, true, now - 200U, true) == NivaloOtaDownload::NOTHING, "an answer before the ping counts not");
    CHECK(download.next(now, true, now, true) == NivaloOtaDownload::END_CONNECTION, "the answer: the connection ends");
    download.ended();
    CHECK(download.away(), "away for the download");
}

// Runs passes until the next action that isn't NOTHING, at most maxMs on.
NivaloOtaDownload::Action until(NivaloOtaDownload &download, uint32_t &now, uint32_t maxMs, bool permitted = true)
{
    const uint32_t end = now + maxMs;
    for (; (int32_t)(end - now) >= 0; now += 100U)
    {
        const NivaloOtaDownload::Action action = download.next(now, true, 0U, permitted);
        if (action != NivaloOtaDownload::NOTHING) return action;
    }
    return NivaloOtaDownload::NOTHING;
}
} // namespace

int main()
{
    {
        context = "a failed first try, then a good one";
        NivaloOtaDownload download;
        uint32_t now = 1000U;
        toFirstTry(download, now);
        CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::TRY_NOW, "the first try");
        download.tried(now, NIVALO_DOWNLOAD_REJECTED, NIVALO_DOWNLOAD_FAILURE_CONNECTION);
        CHECK(download.waitMs() == 5000U, "5 s");
        const uint32_t failedAt = now;
        CHECK(until(download, now, 10000U) == NivaloOtaDownload::TRY_NOW && now - failedAt == 5000U,
              "the second try 5 s later");
        download.tried(now, NIVALO_DOWNLOAD_VERIFIED, NIVALO_DOWNLOAD_FAILURE_NONE);
        CHECK(until(download, now, 1000U) == NivaloOtaDownload::COMPLETE, "complete");
        CHECK(download.outcome() == NIVALO_DOWNLOAD_VERIFIED && download.message()[0] == '\0' && download.tries() == 2U,
              "verified, no message");
        CHECK(!download.active() && until(download, now, 60000U) == NivaloOtaDownload::NOTHING, "once");
        ++checked;
    }
    {
        const NivaloDownloadFailure forGood[] = {NIVALO_DOWNLOAD_FAILURE_IMAGE, NIVALO_DOWNLOAD_FAILURE_REFUSED,
                                                 NIVALO_DOWNLOAD_FAILURE_SLOT};
        for (NivaloDownloadFailure why : forGood)
        {
            context = std::string("never again: ") + NivaloOtaDownload::describe(why);
            NivaloOtaDownload download;
            uint32_t now = 1000U;
            toFirstTry(download, now);
            CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::TRY_NOW, "the first try");
            download.tried(now, NIVALO_DOWNLOAD_REJECTED, why, why == NIVALO_DOWNLOAD_FAILURE_REFUSED ? 404 : 0);
            CHECK(until(download, now, 120000U) == NivaloOtaDownload::COMPLETE, "complete, no second try");
            CHECK(download.outcome() == NIVALO_DOWNLOAD_REJECTED && download.tries() == 1U, "one try, rejected");
            CHECK(std::strncmp(download.message(), "The download failed: ", 21) == 0, download.message());
            ++checked;
        }
    }
    {
        context = "four tries at most";
        NivaloOtaDownload download;
        uint32_t now = 1000U;
        toFirstTry(download, now);
        const uint32_t waits[] = {5000U, 15000U, 45000U};
        CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::TRY_NOW, "the first try");
        for (int i = 0; i < 3; ++i)
        {
            download.tried(now, NIVALO_DOWNLOAD_REJECTED, NIVALO_DOWNLOAD_FAILURE_SERVER, 503);
            const uint32_t failedAt = now;
            CHECK(until(download, now, 60000U) == NivaloOtaDownload::TRY_NOW && now - failedAt == waits[i],
                  "the wait before the next try");
        }
        download.tried(now, NIVALO_DOWNLOAD_REJECTED, NIVALO_DOWNLOAD_FAILURE_SERVER, 503);
        CHECK(until(download, now, 120000U) == NivaloOtaDownload::COMPLETE, "complete after the fourth");
        CHECK(download.outcome() == NIVALO_DOWNLOAD_REJECTED && download.tries() == 4U, "rejected after four tries");
        CHECK(std::string(download.message()) == "The download failed 4 times: the server failed (HTTP 503)",
              download.message());
        CHECK(std::strlen(download.message()) <= NivaloOtaDownload::MessageBytes, "fits a result's message");
        ++checked;
    }
    {
        context = "the deadline passes in a wait";
        NivaloOtaDownload download;
        uint32_t now = 1000U;
        toFirstTry(download, now);
        CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::TRY_NOW, "the first try");
        download.tried(now, NIVALO_DOWNLOAD_REJECTED, NIVALO_DOWNLOAD_FAILURE_TRANSFER);
        now += 1000U;
        CHECK(until(download, now, 1000U, false) == NivaloOtaDownload::COMPLETE, "complete, no try past it");
        CHECK(download.outcome() == NIVALO_DOWNLOAD_ABORTED && download.tries() == 1U, "aborted after one try");
        ++checked;
    }
    {
        context = "the deadline has passed when the first try is due";
        NivaloOtaDownload download;
        uint32_t now = 1000U;
        toFirstTry(download, now);
        CHECK(until(download, now, 1000U, false) == NivaloOtaDownload::COMPLETE, "complete without a try");
        CHECK(download.outcome() == NIVALO_DOWNLOAD_ABORTED && download.tries() == 0U, "aborted");
        ++checked;
    }
    {
        context = "the broker doesn't answer the ping";
        NivaloOtaDownload download;
        uint32_t now = 1000U;
        download.start(7U, now);
        CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::SEND_PING, "a ping");
        CHECK(until(download, now, NivaloOtaDownload::ConfirmMs + 200U) == NivaloOtaDownload::END_CONNECTION &&
                  now - 1000U >= NivaloOtaDownload::ConfirmMs,
              "the connection ends after ConfirmMs");
        download.ended();
        CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::TRY_NOW, "and the download goes on");
        ++checked;
    }
    {
        context = "an uncertain slot is never tried again";
        NivaloOtaDownload download;
        uint32_t now = 1000U;
        toFirstTry(download, now);
        CHECK(download.next(now, true, 0U, true) == NivaloOtaDownload::TRY_NOW, "the first try");
        download.tried(now, NIVALO_DOWNLOAD_UNCERTAIN, NIVALO_DOWNLOAD_FAILURE_SLOT);
        CHECK(until(download, now, 120000U) == NivaloOtaDownload::COMPLETE && download.outcome() ==
                  NIVALO_DOWNLOAD_UNCERTAIN, "complete, uncertain");
        ++checked;
    }
    if (failures == 0)
    {
        std::printf("an update's download: %d cases passed\n", checked);
        return 0;
    }
    std::fprintf(stderr, "an update's download: %d failure(s) in %d cases\n", failures, checked);
    return 1;
}
