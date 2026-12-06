// A sketch that uses SPI through the SDK's device API alone (NivaloDevice.h includes the bridge's transport, which
// uses SPI internally): on the virtual board SPI isn't declared for it, so it can't call stubs that return made-up
// readings.
#include <NivaloDevice.h>

void setup() { (void)SPI.transfer(0x55); }
void loop() {}
