# Nivalo maintained Adafruit DAP fork

This directory contains Nivalo's active Adafruit DAP fork. The maintained
source repository is https://github.com/cwbrandsdal/Nivalo_Adafruit_DAP.
`source/` is an import of official tag `1.8.3` at commit
`8ca356d92e73d0d1005534030849e7ca37324805`, including the upstream BSD license.
`upstream-provenance.json` records normalized upstream hashes and the files
intentionally changed by the fork.

The maintained delta is deliberately small:

1. `Adafruit_DAP_STM32.cpp` adds STM32 device ID `0x421`.
2. Transfers report failure instead of passing it off as success (issue #31).
   `Adafruit_DAP.cpp/.h` check every register and block transfer's status and
   transfer count and copy only the bytes the debugger replied with. Block
   transfers need a word-aligned address; a read returns exactly the bytes
   asked for (a final partial word is read whole), and a write takes whole
   words only, refused before anything is written; the nRF flash writes pad
   their last word with `0xff` (`Adafruit_DAP_nRF5x.cpp`). A checked
   `computeFlashCRC32(addr, size, &crc)` sums what SWD reads and returns false
   on a failed read; the unchecked one returns 0 (the SAM targets' own DSU sum
   hides the checked one). A programmer can't be copied.
   `Adafruit_DAP_STM32.cpp/.h` return those failures from `select()`,
   `programPrepare()`, `programFlash()` and `verifyFlash()`. `select()` reads
   the flash size from its aligned word, refuses a blank or zero size, and
   keeps it only for a recognised device; erasing (mass erase too) and
   programming need this object's `select()` to be the latest successful one
   since the shared SWD port was last connected, by any programmer object
   (`dap_connect()`, which `targetConnect()` calls, another `select()` or
   `deselect()` ends it), and stay inside the flash it found, with arguments
   checked before the flash controller is unlocked.
   Addresses below `0x08000000` are offsets into the flash, as
   `program_start()` returns them, for writing and verifying alike.
   `programFlash()` pads an image's final partial word with `0xff`.
   Flash-busy waits sleep a tick between polls and end after 40 s. The unlock
   keys go only to a locked controller, and LOCK is read back after them, so
   a retry after a failure can program the known-good image. The sticky
   error clear (`dap_target_prepare()`, `deselect()`) includes the write data
   error, which upstream's mask left set. `deselect()` acts only for the
   programmer whose `select()` (failed or not) is the latest since the last
   connect, and stops (and says so) as soon as a later connect or `select()`,
   by any programmer including this one, say from inside its error handler,
   supersedes it; it clears the error first and resets the target only after a
   successful write catches the reset vector and a successful status read
   clears any earlier reset indication. It
   switches halting debug off only once the reset (`DHCSR.S_RESET_ST`) and the
   halt at the new image's reset vector are seen; otherwise the core isn't
   released and that's reported, so the core never resumes where it stopped.
   With the STM32
   target the error handler passed to `begin()` is only told about a failure
   and may return; an OTA handler acts on the return values and
   `error_message`. The SAM and nRF targets still carry on after calling the
   handler, so give them one that doesn't return. `erase()`,
   `program_start()` and `programBlock()` keep upstream's signatures, so they
   stop at the first failure but can't return it.
3. `library.properties` assigns the local fork identity/version and exact
   external dependency constraints.

`tests/host/test_dap_transfer.cpp` runs the STM32 driver against a fake
debugger and target that can fail any transfer.

Both bridge projects resolve this source through the symlink paths in
`fork-manifest.json`. The Nivalo library metadata omits an unconditional
registry dependency because standalone devices do not compile the bridge.
Bridge consumers must install the exact matching DAP release explicitly.

For an upstream refresh, import the new reviewed tag, update provenance hashes,
reapply or retire the delta, and pass drift validation plus both bridge builds.

Bridge `platformio.ini` files repeat the exact DAP-chain versions, including
TinyUSB's MIDI dependency. `SD` is supplied locally by the pinned Espressif32
platform rather than resolved as a floating registry package.

`source/library.json` is the prepared PlatformIO manifest. Publication remains
guarded by `docs/registry-release.md`; the public source repository and immutable
release tags do not by themselves publish a PlatformIO package or submit an
Arduino Library Manager entry.
