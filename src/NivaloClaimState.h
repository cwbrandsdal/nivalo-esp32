#ifndef NIVALO_CLAIM_STATE_H
#define NIVALO_CLAIM_STATE_H

// What nivalo.cli.info.v1 says of the claim (NivaloCliReply.h): the state part's claim, and the claim
// part's failure. Only what storage and the running provisioning confirm (NivaloProvisioning keeps
// one); without Arduino, so the host tests run it.
//
// - unknown before begin() has read storage and decided what the board is;
// - unknown once a claim's pending record may have been written in part (its save failed), until a
//   claim is committed and its pending record cleared, or every record erased, each verified (or a
//   restart reads storage again);
// - unknown while the claim guard holds the board (NivaloClaimGuard.h);
// - else claimed (the board has valid credentials), claiming (a claim runs) or none.
// The last claim failure since boot is said only while the claim is none.

#include <string.h>

class NivaloClaimState
{
public:
    // begin() read storage and decided what the board is.
    void storageRead() { _known = true; }
    // A claim's pending record may have been written in part: its save failed.
    void saveFailed() { _uncertain = true; }
    // Verified: a claim committed and its pending record cleared, or every record erased.
    void confirmed()
    {
        _known = true;
        _uncertain = false;
    }

    // The state part's claim: "unknown", "claimed", "claiming" or "none".
    const char *claim(bool guardEngaged, bool claimed, bool claiming) const
    {
        if (!_known || _uncertain || guardEngaged) return "unknown";
        return claimed ? "claimed" : claiming ? "claiming" : "none";
    }
    // The claim part's failure: lastFailure while claim() is "none", else NULL.
    const char *failure(bool guardEngaged, bool claimed, bool claiming, const char *lastFailure) const
    {
        return strcmp(claim(guardEngaged, claimed, claiming), "none") == 0 ? lastFailure : NULL;
    }

private:
    bool _known = false;
    bool _uncertain = false;
};

#endif
