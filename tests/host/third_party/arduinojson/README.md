# ArduinoJson for the host tests

`ArduinoJson-v6.21.6.h` is the single-header release of ArduinoJson 6.21.6, the
version `library.json` pins for the firmware. It is the release asset
`https://github.com/bblanchon/ArduinoJson/releases/download/v6.21.6/ArduinoJson-v6.21.6.h`,
byte for byte:

```text
SHA-256 8e68afefdb56071b8a34415539818eae3c974b19c0fa7693017f8418d4c85fe0
```

`tests/host/CMakeLists.txt` checks that hash at configure time, so a changed
file fails the build. The host tests used to download the asset on every CI
run, and GitHub's release downloads failed now and then (#103). The PlatformIO
builds take ArduinoJson from the registry and don't use this copy.

`LICENSE.txt` is upstream's, from the `v6.21.6` tag (MIT).
`.gitattributes` keeps both files byte-exact (`-text`).

To move to another version, along with `library.json`:

1. Download the new release's single header.
2. Check its SHA-256 against a second download.
3. Replace the file here, its name in `CMakeLists.txt`, and the hash in both
   places.
