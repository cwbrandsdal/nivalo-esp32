// An update's download, alone (NivaloOtaDownload.h, #172): what can misfire.
// - A failed first try followed by a good one installs the image.
// - A wrong image, or a refusal (HTTP 4xx), is never tried again.
// - The tries stop at the update's deadline, also in a wait.
// - Four tries at most, 5, 15 and 45 s apart; then the result says what failed.
// - Every download ends in exactly one COMPLETE, so its result is always reported; the connection ends only after the
//   acceptance has reached the broker, or after ConfirmMs.
// - Joined with sleep (8.5): a sleep the sketch asked for never starts while an update downloads, the waits between
//   tries included, and its minute counts from the download's end; a sleep poll ends with the connection the
//   download ends. Before the planned restart after an update, what the sketch reported in its callback, what waited
//   for flash and a report that passed the closing check just before the close are kept (NivaloClosing.h).
// - A try's transfer (NivaloImageTransfer) says where it failed: a write into the slot that fails ends the download
//   with one opening of the slot and one result; a stream that closes, ends short or stalls is tried again.
#include "flash_model.h"

#include <NivaloClosing.h>
#include <NivaloOtaDownload.h>
#include <NivaloReadingsLog.h>
#include <NivaloSleep.h>
#include <NivaloSpool.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// The claim's hook, as NivaloDeviceStore.cpp defines it on a board (NivaloSpool.cpp sets it).
bool (*nivaloStartOverReadings)(const char *deviceId) = nullptr;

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

// A try's transfer on a fake stream and slot: the body arrives in 4 KB chunks; the slot's write fails at writeFailsAt
// (0: never), the stream closes at closesAt or stalls from stallsAt (0: never); service() says false from abortAt on.
struct FakePort : NivaloImageTransfer::Port
{
    uint32_t size = 40960U;
    uint32_t sent = 0U;
    uint32_t now = 0U;
    int writes = 0;
    int writeFailsAt = 0;
    int closesAt = 0;
    int stallsAt = 0;
    int services = 0;
    int abortAt = 0;
    bool otherChip = false;
    uint32_t extra = 0U;
    int chunks() const { return (int)(sent / 4096U); }
    int available() override
    {
        if (closesAt != 0 && chunks() + 1 >= closesAt) return -1;
        if (stallsAt != 0 && chunks() + 1 >= stallsAt) return 0;
        const uint32_t left = size + extra - sent;
        return left == 0U ? (sent >= size ? 0 : -1) : (int)(left < 4096U ? left : 4096U);
    }
    int read(uint8_t *data, size_t length) override
    {
        for (size_t i = 0; i < length; ++i) data[i] = (uint8_t)(sent + i);
        if (sent == 0U && length >= 16U) data[0] = otherChip ? 0x00U : 0xE9U;
        sent += (uint32_t)length;
        now += 10U;
        return (int)length;
    }
    bool write(const uint8_t *, size_t) override { return ++writes != writeFailsAt; }
    bool forThisChip(const uint8_t header[16]) override { return header[0] == 0xE9U; }
    bool service() override { return abortAt == 0 || ++services < abortAt; }
    uint32_t nowMs() override { return now; }
    void idle() override { now += 5U; }
};

NivaloImageTransfer::Result transferOn(FakePort &port)
{
    static uint8_t chunk[4096];
    return NivaloImageTransfer::run(port, port.size, chunk, sizeof(chunk), 15000U, 250U);
}

// The device's tries (NivaloDevice::serviceDownload()): each try opens the slot once and runs a transfer on a fresh
// port made by make(try number); passes until COMPLETE. The slot's openings, and the outcome.
template <typename Make>
NivaloDownloadOutcome download(Make make, int &openings, int &completes)
{
    NivaloOtaDownload download;
    uint32_t now = 1000U;
    toFirstTry(download, now);
    openings = 0;
    completes = 0;
    for (int pass = 0; pass < 100000 && (download.active() || completes == 0); ++pass, now += 100U)
    {
        const NivaloOtaDownload::Action action = download.next(now, true, 0U, true);
        if (action == NivaloOtaDownload::TRY_NOW)
        {
            openings++;
            FakePort port = make(openings);
            const NivaloImageTransfer::Result result = transferOn(port);
            download.tried(now, result.complete() ? NIVALO_DOWNLOAD_VERIFIED
                                : result.aborted  ? NIVALO_DOWNLOAD_ABORTED
                                                  : NIVALO_DOWNLOAD_REJECTED,
                           result.why);
        }
        else if (action == NivaloOtaDownload::COMPLETE)
        {
            completes++;
        }
    }
    return download.outcome();
}

const char *const DeviceId = "99999999-9999-4999-8999-999999999999";
const int64_t Base = 1795000000000LL;

// The board's side of a download (NivaloDevice::serviceDownload()) with a sleep of its own: the connection ends with
// the sleep's poll (connectionEnded()), the work tells the sleep, the first failTries tries fail (30 s each), and the
// result comes back on a new connection when reconnects.
struct JoinHost : NivaloOtaDownload::Host
{
    explicit JoinHost(NivaloSleep &s) : sleep(s) {}
    NivaloSleep &sleep;
    uint32_t now = 1000U;
    bool connected = true;
    bool agreed = false;
    bool reconnects = false;
    int failTries = 0;
    int tries = 0;
    bool completed = false;
    NivaloDownloadOutcome outcome = NIVALO_DOWNLOAD_REJECTED;
    uint32_t nowMs() override { return now; }
    void sendPing() override {}
    void endConnection() override
    {
        connected = false;
        sleep.connectionEnded();
    }
    NivaloDownloadOutcome tryOnce(NivaloDownloadFailure *why, int *httpStatus) override
    {
        tries++;
        now += 30000U;
        *httpStatus = 0;
        *why = tries <= failTries ? NIVALO_DOWNLOAD_FAILURE_CONNECTION : NIVALO_DOWNLOAD_FAILURE_NONE;
        return tries <= failTries ? NIVALO_DOWNLOAD_REJECTED : NIVALO_DOWNLOAD_VERIFIED;
    }
    void worked(uint32_t at) override { sleep.workSeen((int64_t)at); }
    void retrying(NivaloDownloadFailure, uint32_t) override {}
    void complete(uint32_t, NivaloDownloadOutcome result, const char *) override
    {
        completed = true;
        outcome = result;
        connected = reconnects;
    }
    // As NivaloDevice::sleepFacts() has them: the download under way is the board's own work.
    NivaloSleepFacts facts(const NivaloOtaDownload &download) const
    {
        NivaloSleepFacts facts;
        facts.nowMs = now;
        facts.claimed = true;
        facts.clockValid = true;
        facts.utcMs = Base + now;
        facts.connected = connected;
        facts.welcomed = connected;
        facts.sleepAgreed = connected && agreed;
        facts.busy = download.active();
        return facts;
    }
};

// The starter API's outbox: what the sketch reported and isn't delivered; keep() takes it to the store.
struct Outbox
{
    explicit Outbox(NivaloSpool &s) : spool(s) {}
    NivaloSpool &spool;
    bool closed = false;
    std::vector<std::string> pending;
    bool report(const char *name, double)
    {
        if (closed) return false;
        pending.push_back(name);
        return true;
    }
    void keep()
    {
        const double value = 21.5;
        for (const std::string &name : pending) (void)spool.store(name.c_str(), &value, nullptr, "C", Base, 0);
        pending.clear();
    }
};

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
    {
        context = "the slot's write fails before the last chunk";
        FakePort port;
        port.writeFailsAt = 3;
        const NivaloImageTransfer::Result result = transferOn(port);
        CHECK(result.why == NIVALO_DOWNLOAD_FAILURE_SLOT && !result.aborted, "the slot's failure, not the transfer's");
        int openings = 0;
        int completes = 0;
        const NivaloDownloadOutcome outcome = download(
            [](int) {
                FakePort each;
                each.writeFailsAt = 3;
                return each;
            },
            openings, completes);
        CHECK(outcome == NIVALO_DOWNLOAD_REJECTED && openings == 1 && completes == 1,
              "one opening of the slot, one result");
        ++checked;
    }
    {
        context = "the stream closes before the end, then a good try";
        FakePort port;
        port.closesAt = 4;
        CHECK(transferOn(port).why == NIVALO_DOWNLOAD_FAILURE_TRANSFER, "the transfer broke off");
        int openings = 0;
        int completes = 0;
        const NivaloDownloadOutcome outcome = download(
            [](int attempt) {
                FakePort each;
                if (attempt == 1) each.closesAt = 4;
                return each;
            },
            openings, completes);
        CHECK(outcome == NIVALO_DOWNLOAD_VERIFIED && openings == 2 && completes == 1, "tried again, installed");
        ++checked;
    }
    {
        context = "the stream stalls";
        FakePort port;
        port.stallsAt = 2;
        const NivaloImageTransfer::Result result = transferOn(port);
        CHECK(result.why == NIVALO_DOWNLOAD_FAILURE_TRANSFER && port.now > 15000U, "a stall past the idle time");
        ++checked;
    }
    {
        context = "the deadline stops a transfer";
        FakePort port;
        port.abortAt = 2;
        port.size = 4096U * 400U;
        const NivaloImageTransfer::Result result = transferOn(port);
        CHECK(result.aborted && !result.complete(), "aborted");
        ++checked;
    }
    {
        context = "the wrong bytes";
        FakePort other;
        other.otherChip = true;
        const NivaloImageTransfer::Result chip = transferOn(other);
        CHECK(chip.why == NIVALO_DOWNLOAD_FAILURE_IMAGE && chip.otherChip, "another chip's image");
        FakePort longer;
        longer.extra = 100U;
        CHECK(transferOn(longer).why == NIVALO_DOWNLOAD_FAILURE_IMAGE, "bytes after the image");
        FakePort exact;
        CHECK(transferOn(exact).complete() && exact.writes == 10, "the whole image, in its chunks");
        ++checked;
    }
    {
        // The sketch asked for a sleep; an update comes: the board downloads with its connection held down, the tries
        // and their waits included, and never sleeps meanwhile; the minute counts from the download's end.
        context = "a sleep asked for while an update downloads";
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(600U, 0);
        JoinHost host(sleep);
        host.failTries = 4;
        NivaloOtaDownload download;
        download.start(7U, host.now);
        bool slept = false;
        int64_t completedAt = -1;
        int64_t sleptAt = -1;
        for (int pass = 0; pass < 20000 && !slept; ++pass, host.now += 100U)
        {
            if (download.active()) download.pass(host, true, host.now, true);
            if (host.completed && completedAt < 0) completedAt = host.now;
            NivaloSleepFacts facts = host.facts(download);
            const NivaloSleep::Action action = sleep.decide(facts);
            if (action == NivaloSleep::END_AND_SLEEP || action == NivaloSleep::SLEEP_SILENT)
            {
                CHECK(!download.active(), "a sleep while the download is under way");
                slept = sleep.lastLook(facts, action) == action;
                if (slept) sleptAt = host.now;
            }
        }
        CHECK(host.tries == 4 && host.completed && host.outcome == NIVALO_DOWNLOAD_REJECTED, "four tries, one result");
        CHECK(slept && completedAt >= 0 && sleptAt - completedAt >= NivaloSleep::GiveUpAfterMs &&
                  sleptAt - completedAt < NivaloSleep::GiveUpAfterMs + 1000,
              "asleep a minute after the download's end, not before");
        ++checked;
    }
    {
        // A sleep poll is open on the connection when an update comes: it ends with the connection the download ends,
        // and the new connection asks again instead of going on the old poll's backBy.
        context = "a sleep poll open when the download ends the connection";
        NivaloSleep sleep;
        sleep.begin(0);
        (void)sleep.request(600U, 0);
        JoinHost host(sleep);
        host.agreed = true;
        host.reconnects = true;
        NivaloSleepFacts facts = host.facts(NivaloOtaDownload());
        CHECK(sleep.decide(facts) == NivaloSleep::POLL, "the sleep poll");
        sleep.polled(1U, host.now, true);
        host.failTries = 4;
        NivaloOtaDownload download;
        download.start(7U, host.now);
        bool stale = false;
        bool askedAgain = false;
        for (int pass = 0; pass < 20000 && !askedAgain; ++pass, host.now += 100U)
        {
            if (download.active()) download.pass(host, true, host.now, true);
            facts = host.facts(download);
            const NivaloSleep::Action action = sleep.decide(facts);
            if (action == NivaloSleep::END_AND_SLEEP && sleep.endBackByMs() != 0) stale = true;
            if (action == NivaloSleep::POLL && host.completed) askedAgain = true;
        }
        CHECK(!stale, "the old poll's backBy taken after the download");
        CHECK(askedAgain, "a new sleep poll on the new connection");
        ++checked;
    }
    {
        // A planned restart after an update: what the sketch reported in its RESTARTING callback, what waited for flash,
        // and a report that passed the closing check just before the close are all in the log after the restart; a
        // report after the close is refused.
        context = "the readings before a planned restart";
        FlashModel flash(8U);
        NivaloSpool spool;
        spool.useFlash(&flash);
        spool.begin(DeviceId, nullptr, nullptr);
        Outbox outbox(spool);
        const double value = 21.5;
        CHECK(outbox.report("callback", value), "reported in the RESTARTING callback");
        CHECK(spool.offer("queued", &value, nullptr, "C", true, Base, 1000), "queued for flash");
        NivaloClosing closing;
        closing.close = [](void *self) { static_cast<Outbox *>(self)->closed = true; };
        closing.keep = [](void *self) { static_cast<Outbox *>(self)->keep(); };
        closing.context = &outbox;
        bool late = false;
        nivaloCloseAndKeep(
            closing, [&]() { spool.settle(true, Base + 2000, 2000); },
            [&]() {
                // Passed the check before the close, lands now.
                outbox.pending.push_back("in flight");
                late = spool.offerAs(spool.generation(), "offered", &value, nullptr, "C", true, Base + 3000, 3000);
            });
        CHECK(!outbox.report("after", value), "refused after the close");
        NivaloReadingsLog log(flash, [](uint8_t *data, size_t length) { std::memset(data, 0x5A, length); });
        CHECK(late && log.open(DeviceId) == NIVALO_LOG_READY && log.liveReadings() == 4U,
              "every reading the sketch was told is kept");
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
