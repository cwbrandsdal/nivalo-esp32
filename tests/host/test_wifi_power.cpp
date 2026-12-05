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

// Only a join the access point heard and then lost points at the power.
void joinsThatPointAtPower()
{
    using namespace NivaloWifiPower;
    require(joinPointsAtPower(true, 0U), "an association without an address didn't lower the power");
    for (uint8_t reason : {15U, 204U, 39U})
        require(joinPointsAtPower(false, reason), "a handshake lost after the association didn't: " + std::to_string(reason));
    for (uint8_t reason : {0U, 2U, 8U, 201U, 202U, 205U})
        require(!joinPointsAtPower(false, reason), "a join the access point never heard lowered it: " + std::to_string(reason));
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

// A running device's connects lower it after perStep failures in a row; one that reaches the network starts
// the count again, and the steps go round.
void connectsStepAndGoRound()
{
    using namespace NivaloWifiPower;
    Policy power;
    power.begin(2U);
    require(!power.failed(ConnectFailuresPerStep), "one connect failure lowered the power");
    power.clearStreak();
    require(!power.failed(ConnectFailuresPerStep), "failures that weren't in a row lowered the power");
    require(power.failed(ConnectFailuresPerStep) && power.step() == 3U, "failures in a row didn't lower it");
    require(!power.failed(ConnectFailuresPerStep) && power.failed(ConnectFailuresPerStep) && power.step() == 0U,
            "the lowest step wasn't followed by full power");
    require(power.stored() == 2U, "a running device's step changed the board's");
    power.startStored();
    require(power.step() == 2U, "a join didn't start at the board's step");
}

// A join the access point never heard: range comes first. A claim that stepped down after one lost handshake
// goes back to full power; a board whose saved step is lower tries full power every other join, and its saved
// step stays.
void unheardJoinsGoBackUp()
{
    using namespace NivaloWifiPower;
    // A board claimed again, its saved step lower: the claim's base is full power all the same.
    Policy claim;
    claim.begin(1U);
    claim.startClaim();
    require(claim.failed(1U) && claim.step() == 1U, "a lost handshake didn't lower the claim's power");
    require(claim.unheard() && claim.step() == 0U, "an unheard attempt at a lowered step stayed there");
    require(!claim.unheard() && claim.step() == 0U, "an unheard attempt at full power moved it");

    Policy board;
    board.begin(1U);
    board.startStored();
    require(board.unheard() && board.step() == 0U, "a board saved at a lower step never tried full power");
    require(board.unheard() && board.step() == 1U, "full power for one try didn't go back to the saved step");
    require(board.stored() == 1U, "an unheard join changed the saved step");
    require(board.failed(1U) && board.step() == 2U && board.unheard() && board.step() == 1U,
            "an unheard join below the saved step didn't go back to it");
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
    connectsStepAndGoRound();
    unheardJoinsGoBackUp();
    storedValueIsBounded();
    attemptRemembersItsAssociation();
    std::cout << "Wi-Fi power: a join the network heard and lost, or a connection that failed in it, lowers the power a "
                 "step; a claim keeps the step it succeeded at\n";
    return 0;
}
