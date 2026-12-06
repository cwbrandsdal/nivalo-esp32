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
   transfer count, copy only the bytes the debugger replied with, read and
   write a final partial word whole (a write pads it with `0xff`), and refuse
   unaligned block transfers. `Adafruit_DAP_STM32.cpp/.h` return those
   failures from `select()`, `programPrepare()`, `programFlash()` and
   `verifyFlash()`, bound every flash-busy wait to 40 s, refuse erase ranges
   past the flash, and write the unlock keys only to a locked controller, so a
   retry after a failure can program the known-good image. The error handler
   passed to `begin()` is only told about a failure and must return; an OTA
   handler acts on the return values and `error_message`. `erase()`,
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
