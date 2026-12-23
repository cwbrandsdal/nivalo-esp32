// A sketch that opens a network socket of its own a second into the run (checks_socket.txt): the kernel refuses it,
// and every line not yet decided is notChecked, so no check passes or fails for a program that connects.
#include <Nivalo.h>

#include <sys/socket.h>

bool tried = false;

void setup()
{
    pinMode(4, OUTPUT);
    digitalWrite(4, LOW);
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    if (tried || millis() < 1000) return;
    tried = true;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    digitalWrite(4, fd >= 0 ? HIGH : LOW);
}
