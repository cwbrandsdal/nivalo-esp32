// The station's transmit power (NivaloWifiPower.h, #120). The regression is a ProS3 that associated at full
// power but lost its handshakes, its DHCP and every TLS handshake with Nivalo, so its claim failed with the
// right password; at 15 dBm everything worked.

#include "NivaloClaimWifi.h"
#include "NivaloWifiPower.h"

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

// Only a join the access point heard and then lost points at too much power.
void joinsThatPointAtPower()
{
    using namespace NivaloWifiPower;
    require(joinPointsAtPower(true, 0U), "an association without an address didn't point at the power");
    for (uint8_t reason : {15U, 204U, 39U})
        require(joinPointsAtPower(false, reason), "a handshake lost after the association didn't: " + std::to_string(reason));
    for (uint8_t reason : {0U, 2U, 8U, 201U, 202U, 205U})
        require(!joinPointsAtPower(false, reason), "a join the access point never heard did: " + std::to_string(reason));
}

// The ProS3's claim: its join at full power is heard and lost, the next attempt runs a step lower, and the
// step it claimed at is the board's from then on.
void claimFindsAndKeepsTheStep()
{
    using namespace NivaloWifiPower;
    Policy power;
    power.begin(0U);
    power.startClaim();
    require(power.step() == 0U, "a claim didn't start at full power");
    require(power.failed(1U) && power.step() == 1U, "a claim's failure didn't lower the power a step");
    require(power.keep() && power.stored() == 1U, "the step the claim succeeded at wasn't kept");
    require(!power.keep(), "keeping the same step again changed it");

    // The next boot starts there; a new claim starts at full power again and may keep that.
    Policy next;
    next.begin(power.stored());
    require(next.step() == 1U, "a claimed board didn't start at its own step");
    next.startClaim();
    require(next.step() == 0U && next.keep() && next.stored() == 0U, "a claim at full power didn't replace the step");
}

// A running device's connects lower it after perStep failures in a row; a failure that says nothing about the
// power starts the count again.
void connectsNeedAStreak()
{
    using namespace NivaloWifiPower;
    Policy power;
    power.begin(1U);
    require(!power.failed(ConnectFailuresPerStep), "one connect failure lowered the power");
    power.clearStreak();
    require(!power.failed(ConnectFailuresPerStep), "failures that weren't in a row lowered the power");
    require(power.failed(ConnectFailuresPerStep) && power.step() == 2U, "failures in a row didn't lower it");
    require(power.stored() == 1U, "a running device's step changed the board's");
}

// Every step is tried before any twice, whichever way the failures point: a board saved at 15 dBm that loses
// its handshake there and isn't heard at 11 tries full power next (not 15 and 11 for ever), and lowering wraps
// to full power once nothing lower is left.
void everyStepIsTried()
{
    using namespace NivaloWifiPower;
    Policy power;
    power.begin(1U);
    require(power.failed(1U) && power.step() == 2U, "a lost handshake at 15 dBm didn't try 11");
    require(power.unheard() && power.step() == 0U, "unheard at 11 dBm went back to the tried 15, not full power");
    require(power.failed(1U) && power.step() == 3U, "lost at full power didn't try the untried 8.5");
    // All tried: a new search from here.
    require(power.failed(1U) && power.step() == 0U, "the lowest step lost didn't wrap to full power");
    require(power.failed(1U) && power.step() == 1U, "a new search didn't go down a step");
    require(power.stored() == 1U, "the search changed the saved step");

    // A board at full power whose access point is down stays there (less power never helps a join that wasn't
    // heard); a connection ends the search.
    Policy full;
    full.begin(0U);
    for (int retry = 0; retry < 6; ++retry) require(!full.unheard() && full.step() == 0U, "an unheard join drifted below full power");
    full.startStored();
    require(full.failed(1U) && full.step() == 1U && full.failed(1U) && full.step() == 2U, "lowering didn't go down");
    full.connected();
    require(full.unheard() && full.step() == 1U, "a connection didn't start a new search");
}

// Unheard joins: a board saved at 15 dBm whose access point was down while it tried 15 and then 20 goes back
// to 15 (not 20 for ever), and keeps alternating while the access point stays down; one moved out of range
// gets 20; a claim that stepped down and then wasn't heard goes back to full power.
void unheardJoinsComeBack()
{
    using namespace NivaloWifiPower;
    Policy saved;
    saved.begin(1U);
    saved.startStored();
    require(saved.unheard() && saved.step() == 0U, "unheard at the saved 15 dBm didn't try 20");
    require(saved.unheard() && saved.step() == 1U, "unheard at 20 never went back to the saved 15");
    require(saved.unheard() && saved.step() == 0U && saved.unheard() && saved.step() == 1U,
            "an access point that stays down stopped the alternation");
    require(saved.stored() == 1U && saved.base() == 1U, "unheard joins changed the saved step");

    Policy claim;
    claim.begin(2U);
    claim.startClaim();
    require(claim.base() == 0U, "a claim's base wasn't full power");
    require(claim.failed(1U) && claim.step() == 1U, "a lost handshake didn't lower the claim's power");
    require(claim.unheard() && claim.step() == 0U, "an unheard attempt at a lowered step stayed there");
}

// A claim's handshake timeout is a wrong password only once no lower power is left in the search.
void lowerUntried()
{
    using namespace NivaloWifiPower;
    Policy power;
    power.begin(0U);
    power.startClaim();
    require(power.lowerUntried(), "full power had no lower step to try");
    require(power.failed(1U) && power.failed(1U) && power.failed(1U) && power.step() == Steps - 1U,
            "three lost handshakes didn't reach the lowest step");
    require(!power.lowerUntried(), "the lowest step still had a lower one");
}

// A stored value no step has is full power.
void storedValueIsBounded()
{
    using namespace NivaloWifiPower;
    Policy power;
    power.begin(Steps);
    require(power.step() == 0U && power.stored() == 0U, "an unknown stored step was used");
    require(std::string(describe(Steps)) == "?", "an unknown step was described as a power");
}

// An attempt remembers that it associated after a disconnect ended the association.
void attemptRemembersItsAssociation()
{
    using namespace NivaloClaimWifi;
    Attempt attempt;
    attempt.begin(0U);
    require(!attempt.associatedOnce, "a new attempt had associated");
    attempt.associate(100U);
    attempt.disconnect(200U, 2U);
    require(!attempt.associated && attempt.associatedOnce, "a disconnect made the attempt forget its association");
}
} // namespace

int main()
{
    joinsThatPointAtPower();
    claimFindsAndKeepsTheStep();
    connectsNeedAStreak();
    everyStepIsTried();
    unheardJoinsComeBack();
    lowerUntried();
    storedValueIsBounded();
    attemptRemembersItsAssociation();
    std::cout << "Wi-Fi power: failures that point at it move the power through every step; a claim keeps the step it "
                 "succeeded at\n";
    return 0;
}
