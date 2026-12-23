#ifndef NIVALO_SDK_COMMIT_H
#define NIVALO_SDK_COMMIT_H

// The SDK's source commit, which every v1.2 birth reports as x.commit (README, "What a board reports"):
//   - a git checkout (PlatformIO's git install, a local symlink): scripts/nivalo_sdk_commit.py, the
//     library's build script, defines NIVALO_SDK_COMMIT from it when the checkout has no changes, untracked
//     files included;
//   - an archive (the registry's, a GitHub download for the Arduino IDE): git archive writes the commit
//     into the line below (.gitattributes, export-subst);
//   - any build may define NIVALO_SDK_COMMIT itself.
// Otherwise the text below is no commit, and the birth leaves x.commit out.
#ifndef NIVALO_SDK_COMMIT
#define NIVALO_SDK_COMMIT "$Format:%H$"
#endif

#include "NivaloWire.h"

// The commit as 40 lowercase hex digits, or NULL when the build doesn't know it.
inline const char *nivaloSdkCommit()
{
    static const char commit[] = NIVALO_SDK_COMMIT;
    return nivaloIsLowerHex(commit, 40U) ? commit : NULL;
}

#endif
