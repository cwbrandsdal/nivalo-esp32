// Hello: claims the board, brings it online and keeps it connected. No peripherals, no billed
// messages. The environment, firmware trust, firmware identity and board pins come from the build
// profile (platformio.ini), never from this file.
#include <Nivalo.h>

void setup()
{
    // Holding the board's BOOT button for 3 s, once it runs, opens the setup Wi-Fi. A sketch that
    // uses that pin for something else leaves this line out.
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }