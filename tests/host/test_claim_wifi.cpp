// A claim's Wi-Fi attempts (NivaloClaimWifi.h, #115): a single failed association no longer decides a
// claim, the reasons a wrong password and a missing network give end it early, and anything else ends
// with the window. A board that refused a claim whose Wi-Fi was right, as the NodeMCU's did, is the
// regression.

#include "NivaloClaimWifi.h"

#include <cstdlib>
#include <cstring>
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

bool same(const char *actual, const char *expected)
{
    return actual == expected || (actual != NULL && expected != NULL && strcmp(actual, expected) == 0);
}

// The reasons ESP-IDF gives, as the station reports them.
void classifies()
{
    using namespace NivaloClaimWifi;
    require(classify(201U) == NOT_FOUND, "NO_AP_FOUND is a missing network");
    for (uint8_t reason : {14U, 15U, 23U, 202U, 204U})
        require(classify(reason) == REFUSED, "a handshake or authentication failure reads as refused: " + std::to_string(reason));
    for (uint8_t reason : {0U, 1U, 2U, 4U, 200U, 203U, 205U})
        require(classify(reason) == FAILED, "another reason says nothing more: " + std::to_string(reason));
    require(ownDisconnect(8U) && !ownDisconnect(15U), "only ASSOC_LEAVE is the SDK's own disconnect");
}

// The regression: one handshake timeout with the right password is followed by another attempt, and
// failures of other kinds don't add up to a refusal.
void oneFailureDoesNotDecide()
{
    using namespace NivaloClaimWifi;
    Attempts attempts;
    attempts.reset();
    require(attempts.ended(REFUSED, false) == NULL, "one refusal decided the claim");
    require(attempts.ended(FAILED, false) == NULL, "a refusal and a failure decided the claim");
    require(attempts.ended(REFUSED, false) == NULL, "refusals that aren't in a row decided the claim");
    require(attempts.ended(NOT_FOUND, false) == NULL, "one missing network decided the claim");
    require(attempts.endedCount() == 4U, "attempts not counted");
}

// A wrong password and a missing network end the claim early, each with its own reason.
void agreeingReasonsEndEarly()
{
    using namespace NivaloClaimWifi;
    Attempts attempts;
    attempts.reset();
    require(attempts.ended(REFUSED, false) == NULL && attempts.ended(REFUSED, false) == NULL,
            "two refusals in a row decided the claim");
    require(same(attempts.ended(REFUSED, false), NivaloClaimFailureWifiRefused), "three refusals in a row didn't");

    // A handshake timeout with a lower transmit power left to try (NivaloWifiPower.h) gets that try; the refusal
    // stands once none is left, or when the window ends first.
    attempts.reset();
    require(attempts.ended(REFUSED, false) == NULL && attempts.ended(REFUSED, false) == NULL &&
                attempts.ended(REFUSED, false, true) == NULL,
            "a third handshake timeout with a lower power left decided the claim");
    require(same(attempts.ended(REFUSED, false, false), NivaloClaimFailureWifiRefused),
            "a fourth with no lower power left didn't");
    attempts.reset();
    require(attempts.ended(REFUSED, false) == NULL && attempts.ended(REFUSED, false) == NULL &&
                attempts.ended(REFUSED, false, true) == NULL,
            "a third handshake timeout with a lower power left decided the claim");
    require(same(attempts.ended(FAILED, true), NivaloClaimFailureWifiRefused),
            "the window cut the lower power's try short and lost the refusal");

    // One extra try per join: the next handshake timeout is the refusal, lower power left or not.
    attempts.reset();
    require(attempts.ended(REFUSED, false) == NULL && attempts.ended(REFUSED, false) == NULL &&
                attempts.ended(REFUSED, false, true) == NULL,
            "a third handshake timeout with a lower power left decided the claim");
    require(same(attempts.ended(REFUSED, false, true), NivaloClaimFailureWifiRefused), "a second extra try was given");

    // The extra try ends the claim as a refusal whatever else ended it (reasons 15, 15, 15, then 39): no fifth.
    attempts.reset();
    require(attempts.ended(REFUSED, false) == NULL && attempts.ended(REFUSED, false) == NULL &&
                attempts.ended(REFUSED, false, true) == NULL,
            "a third handshake timeout with a lower power left decided the claim");
    require(same(attempts.ended(FAILED, false), NivaloClaimFailureWifiRefused), "the extra try was followed by another");

    // An association in the extra try answers the refusal: the password was taken.
    attempts.reset();
    require(attempts.ended(REFUSED, false) == NULL && attempts.ended(REFUSED, false) == NULL &&
                attempts.ended(REFUSED, false, true) == NULL,
            "a third handshake timeout with a lower power left decided the claim");
    require(attempts.ended(FAILED, false, false, true) == NULL, "an association without an address decided the claim");
    require(same(attempts.ended(FAILED, true), NivaloClaimFailureWifiFailed),
            "a refusal an association answered still called the password wrong");

    attempts.reset();
    require(attempts.ended(NOT_FOUND, false) == NULL, "one missing network decided the claim");
    require(same(attempts.ended(NOT_FOUND, false), NivaloClaimFailureWifiNotFound), "two missing networks in a row didn't");

    // A reset (the next claim) starts again.
    attempts.reset();
    require(attempts.ended(NOT_FOUND, false) == NULL, "a reset kept the earlier attempts");
}

// Once the window has passed, the last attempt's outcome is the reason.
void windowEnds()
{
    using namespace NivaloClaimWifi;
    Attempts attempts;
    attempts.reset();
    require(attempts.ended(FAILED, false) == NULL, "a failure inside the window decided the claim");
    require(same(attempts.ended(FAILED, true), NivaloClaimFailureWifiFailed), "the window passed without a failure");
    attempts.reset();
    require(same(attempts.ended(REFUSED, true), NivaloClaimFailureWifiRefused), "the window's last refusal isn't the reason");
    attempts.reset();
    require(same(attempts.ended(NOT_FOUND, true), NivaloClaimFailureWifiNotFound), "the window's last missing network isn't the reason");
}

// An attempt ends SettleMs after a disconnect, DhcpMs after an association without an address, or
// AttemptMs after it began, across the millis() wrap. The core's own retry (an association after the
// disconnect) and the station's own disconnects end nothing.
void attemptsEnd()
{
    using namespace NivaloClaimWifi;
    const uint32_t begun = 0xFFFFF000U;
    Attempt attempt;
    attempt.begin(begun);
    require(!attempt.ended(begun + 1000U), "an attempt ended early");
    require(attempt.ended(begun + AttemptMs) && attempt.outcome() == FAILED, "an attempt outlived its limit across the wrap");

    attempt.begin(begun);
    attempt.disconnect(begun + 1000U, ReasonAssocLeave);
    require(!attempt.disconnected && !attempt.ended(begun + 1000U + SettleMs), "the station's own disconnect ended the attempt");
    attempt.disconnect(begun + 2000U, ReasonFourWayHandshakeTimeout);
    require(!attempt.ended(begun + 2000U + SettleMs - 1U), "an attempt ended before its disconnect settled");
    require(attempt.ended(begun + 2000U + SettleMs) && attempt.outcome() == REFUSED, "a settled disconnect didn't end the attempt");

    // The core retried once by itself and associated: the station gets DhcpMs for an address.
    attempt.associate(begun + 2500U);
    require(!attempt.ended(begun + 2000U + SettleMs) && !attempt.ended(begun + 2500U + DhcpMs - 1U),
            "an association waiting for its address was torn down");
    require(attempt.ended(begun + 2500U + DhcpMs) && attempt.outcome() == FAILED, "an association without an address never ended");
    attempt.disconnect(begun + 3000U, ReasonNoApFound);
    require(!attempt.associated && attempt.outcome() == NOT_FOUND, "a disconnect after the association didn't count");
}
} // namespace

int main()
{
    classifies();
    oneFailureDoesNotDecide();
    agreeingReasonsEndEarly();
    windowEnds();
    attemptsEnd();
    std::cout << "claim Wi-Fi: a single failed association never decides a claim; a wrong password or a missing network ends it early\n";
    return 0;
}
