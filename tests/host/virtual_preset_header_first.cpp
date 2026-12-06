// A sketch that includes the SDK's board profiles before anything else: the build's chip still decides a preset's
// verdict, so the Feather's preset on another chip fails as in the board build (the virtual recipe defines
// ESP_PLATFORM, so NivaloBoard.h reads sdkconfig.h first, whatever comes before it).
#include <NivaloBoard.h>
#include <Arduino.h>

void setup() {}
void loop() {}
