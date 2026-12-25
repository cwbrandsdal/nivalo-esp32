#ifndef NIVALO_SETUP_BUTTON_H
#define NIVALO_SETUP_BUTTON_H

// The setup button (README, "Setup button"): hold it for 3 s, once the board is running, to open the
// password-protected setup Wi-Fi. Without Arduino, so the host tests run it on a simulated pin.
//
// - Off unless the sketch sets a pin (Nivalo.setupButton(), NivaloProvisioningConfig::setupButtonPin),
//   also on a board profile that has a BOOT button. An off button never configures or reads any pin,
//   so the SDK owns no GPIO by default, and a pin the sketch uses for something else is left alone.
// - On, its pin is configured as an input with a pull towards released at begin(), never before
//   (the BOOT pin's reset-time strapping is the ROM's). It arms only once the pin has read
//   released for ArmMs, so a button held through startup, or a pin the board holds active, never
//   opens setup.
// - Armed, a press counts once its level has been stable for DebounceMs; held for the hold time, and
//   still held at that sample, it triggers once, and it arms again only after a stable release.
//
// Io: void configure(int pin, bool activeLow) and bool pressed(int pin, bool activeLow).

#include <stdint.h>

template <typename Io>
class NivaloSetupButton
{
public:
    static const uint32_t DebounceMs = 50U;
    static const uint32_t ArmMs = 500U;

    // pin < 0 turns the button off.
    void configure(int pin, bool activeLow, uint32_t holdMs)
    {
        _pin = pin < 0 ? -1 : pin;
        _activeLow = activeLow;
        _holdMs = holdMs;
        _state = BUTTON_OFF;
    }
    bool enabled() const { return _pin >= 0; }
    // An armed press is held now: its release or the end of the hold decides.
    bool holding() const { return _state == BUTTON_HELD; }

    // Configures the pin of an enabled button and starts waiting for a stable release.
    void begin(Io &io, uint32_t now)
    {
        if (!enabled())
        {
            _state = BUTTON_OFF;
            return;
        }
        io.configure(_pin, _activeLow);
        _state = BUTTON_WAIT_RELEASE;
        _level = true;
        _candidate = true;
        _candidateSince = now;
        _stableSince = now;
    }

    // True once per completed hold. Reads the pin only when the button is enabled and begun.
    bool poll(Io &io, uint32_t now)
    {
        if (_state == BUTTON_OFF) return false;
        const bool raw = io.pressed(_pin, _activeLow);
        // A level the previous samples showed for the debounce interval counts, also when this sample
        // already shows another one (a release seen before a gap in polling ends the hold it interrupts),
        // and the state follows it before the new sample is taken.
        if (settle(now)) (void)step(now, _level);
        if (raw != _candidate)
        {
            _candidate = raw;
            _candidateSince = now;
        }
        (void)settle(now);
        return step(now, raw);
    }

private:
    // The candidate became the debounced level: it lasted DebounceMs.
    bool settle(uint32_t now)
    {
        if (_candidate == _level || (uint32_t)(now - _candidateSince) < DebounceMs) return false;
        _level = _candidate;
        _stableSince = _candidateSince;
        return true;
    }

    // The state for the debounced level; true when a hold completes, which needs the current sample
    // (raw) still pressed too.
    bool step(uint32_t now, bool raw)
    {
        switch (_state)
        {
        case BUTTON_WAIT_RELEASE:
            if (!_level && (uint32_t)(now - _stableSince) >= ArmMs) _state = BUTTON_ARMED;
            return false;
        case BUTTON_ARMED:
            if (_level)
            {
                _state = BUTTON_HELD;
                _pressedAt = _stableSince;
            }
            return false;
        case BUTTON_HELD:
            if (!_level)
            {
                _state = BUTTON_ARMED;
                return false;
            }
            // Only while it is still held now: a release this sample shows (still being debounced, after a
            // gap in polling, say) never counts as a completed hold.
            if (!raw || !_candidate || (uint32_t)(now - _pressedAt) < _holdMs) return false;
            _state = BUTTON_WAIT_RELEASE;
            return true;
        case BUTTON_OFF:
        default:
            return false;
        }
    }

private:
    enum State
    {
        BUTTON_OFF,
        BUTTON_WAIT_RELEASE,
        BUTTON_ARMED,
        BUTTON_HELD
    };

    int _pin = -1;
    bool _activeLow = true;
    uint32_t _holdMs = 3000U;
    State _state = BUTTON_OFF;
    // The debounced level (true: pressed), the raw level it may change to, and since when.
    bool _level = true;
    bool _candidate = true;
    uint32_t _candidateSince = 0U;
    uint32_t _stableSince = 0U;
    uint32_t _pressedAt = 0U;
};

#endif
