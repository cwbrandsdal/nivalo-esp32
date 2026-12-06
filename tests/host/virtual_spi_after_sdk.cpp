// A sketch that includes SPI.h after the SDK's device API, which includes it internally for the bridge
// (NivaloDevice.h, NivaloLinkSpiTransport.h): still refused, with the virtual board's own message, so a virtual
// program never runs SPI stubs that return made-up readings.
#include <NivaloDevice.h>
#include <SPI.h>

void setup() {}
void loop() {}
