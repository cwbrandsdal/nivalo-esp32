// Hello: claims the board, brings it online and keeps it connected. No peripherals, no billed
// messages. The environment, firmware trust, firmware identity and board pins come from the build
// profile (platformio.ini), never from this file.
#include <Nivalo.h>

void setup() { Nivalo.begin(); }

void loop() { Nivalo.loop(); }
