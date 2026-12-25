// The setup button (NivaloSetupButton.h) on a simulated pin. An off button configures and reads no
// pin, so a GPIO the sketch drives is never touched; an on button opens setup only after a stable
// release, a debounced press held for the whole hold time, once per press.

#include "NivaloSetupButton.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

struct FakePin
{
    int configuredPin = -100;
    bool configuredActiveLow = false;
    unsigned configures = 0U;
    unsigned reads = 0U;
    bool down = false;
    void configure(int pin, bool activeLow)
    {
        ++configures;
        configuredPin = pin;
        configuredActiveLow = activeLow;
    }
    bool pressed(int, bool)
    {
        ++reads;
        return down;
    }
};

typedef NivaloSetupButton<FakePin> Button;
const uint32_t HoldMs = 3000U;

// Polls every 10 ms from now up to (not including) until; true when any poll triggered. firedAt: the
// time of the last trigger.
bool run(Button &button, FakePin &pin, uint32_t &now, uint32_t until, unsigned *triggers = nullptr,
         uint32_t *firedAt = nullptr)
{
    bool fired = false;
    for (; now < until; now += 10U)
        if (button.poll(pin, now))
        {
            fired = true;
            if (triggers != nullptr) ++*triggers;
            if (firedAt != nullptr) *firedAt = now;
        }
    return fired;
}

void offButtonTouchesNoPin()
{
    for (int pin : {-1, -5})
    {
        FakePin fake;
        Button button;
        button.configure(pin, true, HoldMs);
        require(!button.enabled(), "a negative pin turned the button on");
        button.begin(fake, 0U);
        uint32_t now = 0U;
        fake.down = true;
        require(!run(button, fake, now, 20000U), "an off button opened setup");
        require(fake.configures == 0U && fake.reads == 0U, "an off button configured or read a pin");
    }
    // Configured but never begun (provisioning stopped before it): nothing read either.
    FakePin fake;
    Button button;
    button.configure(9, true, HoldMs);
    uint32_t now = 0U;
    fake.down = true;
    require(!run(button, fake, now, 10000U) && fake.reads == 0U && fake.configures == 0U,
            "a button that was never begun read its pin");
}

void onButton()
{
    FakePin fake;
    Button button;
    button.configure(9, true, HoldMs);
    button.begin(fake, 0U);
    require(fake.configures == 1U && fake.configuredPin == 9 && fake.configuredActiveLow, "the pin wasn't configured once");

    // Held through startup: never opens setup, however long.
    fake.down = true;
    uint32_t now = 0U;
    require(!run(button, fake, now, 20000U), "a button held through startup opened setup");
    // Released, but not for ArmMs yet: a press right after doesn't count.
    fake.down = false;
    run(button, fake, now, now + Button::ArmMs - 100U);
    fake.down = true;
    require(!run(button, fake, now, now + HoldMs + 1000U), "a press before the button armed opened setup");
    // Released for ArmMs: armed. Bounces shorter than DebounceMs don't start or end a press.
    fake.down = false;
    run(button, fake, now, now + Button::ArmMs + 100U);
    for (int bounce = 0; bounce < 20; ++bounce)
    {
        fake.down = !fake.down;
        require(!button.poll(fake, now), "a bounce opened setup");
        now += 10U;
    }
    fake.down = false;
    run(button, fake, now, now + 200U);
    // A press released before the hold time: nothing.
    fake.down = true;
    require(!run(button, fake, now, now + HoldMs - 200U), "a press shorter than the hold opened setup");
    fake.down = false;
    run(button, fake, now, now + 200U);
    // A press held for the hold time: setup opens once, however long it is held after that.
    fake.down = true;
    unsigned triggers = 0U;
    const uint32_t pressedAt = now;
    uint32_t firedAt = 0U;
    run(button, fake, now, now + HoldMs + Button::DebounceMs + 20U, &triggers, &firedAt);
    require(triggers == 1U, "a full hold didn't open setup exactly once");
    require(firedAt - pressedAt >= HoldMs && firedAt - pressedAt <= HoldMs + 10U,
            "setup opened before the hold time, or late: after " + std::to_string(firedAt - pressedAt) + " ms");
    run(button, fake, now, now + 20000U, &triggers);
    require(triggers == 1U, "a button kept held opened setup again");
    // Released and armed again: a second hold opens it again.
    fake.down = false;
    run(button, fake, now, now + Button::ArmMs + 100U);
    fake.down = true;
    run(button, fake, now, now + HoldMs + 200U, &triggers);
    require(triggers == 2U, "a second hold after a release didn't open setup");

    // A short press, then a gap in polling longer than the hold (a network call blocks the service):
    // the first sample after the gap reads released, and setup doesn't open (#107 review).
    FakePin gap;
    Button gapped;
    gapped.configure(9, true, HoldMs);
    gapped.begin(gap, 0U);
    uint32_t clock0 = 0U;
    run(gapped, gap, clock0, 600U);
    gap.down = true;
    require(!gapped.poll(gap, 600U) && !gapped.poll(gap, 650U), "test setup: the press fired at once");
    gap.down = false;
    require(!gapped.poll(gap, 4000U) && !gapped.poll(gap, 4010U) && !gapped.poll(gap, 4060U),
            "a short press opened setup after a gap in polling");
    // A press that bounces released at the moment the hold completes doesn't fire either.
    gap.down = true;
    uint32_t clock1 = 5000U;
    run(gapped, gap, clock1, 5000U + HoldMs - 20U);
    gap.down = false;
    require(!gapped.poll(gap, 5000U + HoldMs + 5U), "a hold fired on a sample that read released");
    // The bounce was shorter than the debounce, so the hold never ended: it fires once the pin reads
    // pressed again.
    gap.down = true;
    require(gapped.poll(gap, 5000U + HoldMs + 15U), "a hold with a bounce shorter than the debounce didn't fire when pressed again");

    // A release seen before a gap in polling ends the hold it interrupts (#107 review r2): pressed and
    // debounced at 650 ms, released at 700 ms, pressed again when polling resumes at 4,000 ms. Setup
    // opens only after a fresh 3 s hold from 4,000 ms.
    FakePin resumed;
    Button again;
    again.configure(9, true, HoldMs);
    again.begin(resumed, 0U);
    uint32_t clock2 = 0U;
    run(again, resumed, clock2, 600U);
    resumed.down = true;
    require(!again.poll(resumed, 600U) && !again.poll(resumed, 650U), "test setup: the press fired at once");
    resumed.down = false;
    require(!again.poll(resumed, 700U), "test setup: the release fired");
    resumed.down = true;
    require(!again.poll(resumed, 4000U), "a hold interrupted by a release before a polling gap opened setup");
    uint32_t firedAt2 = 0U;
    unsigned triggers2 = 0U;
    clock2 = 4010U;
    run(again, resumed, clock2, 4000U + HoldMs + 100U, &triggers2, &firedAt2);
    require(triggers2 == 1U && firedAt2 >= 4000U + HoldMs, "the fresh hold after the gap didn't open setup once, 3 s after it began");

    // millis() wraps around during a hold.
    FakePin wrapped;
    Button late;
    late.configure(0, true, HoldMs);
    uint32_t start = UINT32_MAX - 1000U;
    late.begin(wrapped, start);
    uint32_t clock = start;
    for (int step = 0; step < 100; ++step, clock += 10U) (void)late.poll(wrapped, clock);
    wrapped.down = true;
    unsigned wrappedTriggers = 0U;
    for (int step = 0; step < 400; ++step, clock += 10U)
        if (late.poll(wrapped, clock)) ++wrappedTriggers;
    require(wrappedTriggers == 1U, "a hold across the millis() wrap didn't open setup exactly once");
}
} // namespace

// Whether an armed press is held now (holding()): a sleep waits for it (#189). Not while held through startup, nor
// once the hold opened setup or the button was let go.
void holdingCases()
{
    FakePin fake;
    Button button;
    button.configure(9, true, HoldMs);
    button.begin(fake, 0U);
    fake.down = true;
    uint32_t now = 0U;
    run(button, fake, now, 5000U);
    require(!button.holding(), "a button held through startup counted as an armed hold");
    fake.down = false;
    run(button, fake, now, now + Button::ArmMs + 100U);
    require(!button.holding(), "an armed button not pressed counted as held");
    fake.down = true;
    run(button, fake, now, now + Button::DebounceMs + 20U);
    require(button.holding(), "an armed press didn't count as held");
    fake.down = false;
    run(button, fake, now, now + Button::DebounceMs + 20U);
    require(!button.holding(), "a press let go still counted as held");
    fake.down = true;
    unsigned triggers = 0U;
    run(button, fake, now, now + HoldMs + Button::DebounceMs + 20U, &triggers);
    require(triggers == 1U && !button.holding(), "a completed hold still counted as held");
}

int main()
{
    offButtonTouchesNoPin();
    onButton();
    holdingCases();
    std::cout << "setup button: off touches no pin; on opens setup once per full, debounced hold after a stable release\n";
    return 0;
}
