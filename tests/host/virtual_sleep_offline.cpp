// Sleep through the real NivaloDevice (protocol v1.2, sections 8.5 and 19.2), on the virtual board with its sleep
// path switched on for the test (NivaloDevice::sleepTestHook): a claimed board that wakes, measures and can't reach
// Nivalo has its reading in flash before it sleeps without a word, a minute after it asked, for the rest of its
// interval; the next start finds the reading there. The reading is only queued for flash (as the starter API's
// reporter queues it on the sketch's task) and the spool's own turn never runs, so only the sleep writes it.
#include <Arduino.h>
#include <NivaloDevice.h>
#include <NivaloReadingsLog.h>
#include <NivaloVirtualBoard.h>

#include "flash_model.h"

#include <stdio.h>
#include <stdlib.h>

namespace
{
const char DeviceId[] = "0d3c1d2e-1111-4222-8333-444455556666";
const int64_t IntervalMs = 15LL * 60LL * 1000LL;

bool slept = false;
bool sleptWithEnd = true;
int64_t sleptForMs = 0;

void onSleep(int64_t timerMs, bool withEnd)
{
    slept = true;
    sleptWithEnd = withEnd;
    sleptForMs = timerMs;
}

void randomBytes(uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i) data[i] = (uint8_t)(rand() & 0xFF);
}

int fail(const char *what)
{
    fprintf(stderr, "FAILED: %s\n", what);
    return 1;
}
} // namespace

void setup()
{
    NivaloDevice::sleepTestHook = onSleep;
    static FlashModel flash(32U);
    static NivaloDevice device;
    device.spool().useFlash(&flash);
    device.spool().begin(DeviceId, NULL, NULL);
    // The starter API's service, as at its start: a claimed board, nothing a person opened.
    NivaloSleepContext context;
    context.claimed = true;
    device.sleepContext(context);
    const int64_t askedAtMs = (int64_t)millis();
    device.sleepFor((uint32_t)(IntervalMs / 1000LL));
    // The wake's measurement, taken while offline: queued for flash.
    const double temperature = 21.5;
    if (!device.spool().offer("temperature", &temperature, NULL, "C", false, 0, askedAtMs))
        exit(fail("the reading wasn't taken for flash"));
    // A minute without Wi-Fi, a second at a time: the sleep's turns.
    for (int second = 0; second <= 61 && !slept; ++second)
    {
        nivaloVirtualAdvanceClockForTest(1000000ULL);
        device.serviceSleep();
        if (device.sleepDue()) device.sleepNow();
    }
    if (!slept || sleptWithEnd) exit(fail("no sleep without a word a minute after the request"));
    const int64_t awakeMs = (int64_t)millis() - askedAtMs;
    if (sleptForMs > IntervalMs - 60000LL || sleptForMs < IntervalMs - awakeMs - 1000LL)
        exit(fail("the timer isn't the rest of the interval"));
    // The next start: a log opened afresh on the same flash finds the reading.
    NivaloReadingsLog log(flash, randomBytes);
    if (log.open(DeviceId) != NIVALO_LOG_READY || log.liveReadings() != 1U || !log.pending())
        exit(fail("the reading isn't in flash"));
    printf("sleep offline: ok\n");
    exit(0);
}

void loop() {}
