// The sensor models under several tasks (virtual/check/CheckInputs.h, Wire.cpp): in a device run wired by
// inputs_tasks.txt, one task reads a BME280 at 0x76, another a second one at 0x77 on the same Wire, a third a DS18B20
// and a fourth a DHT22, each through its own library, while setup() changes their fields back and forth as the board
// channel's inputs do. Every reading must be one of the values set: one task's transaction run into another's, or a
// model read while an input changes it, gives another (or worse). A fifth task probes an address nobody answers with
// endTransmission(false) and goes on without a read, as a sketch looking for an optional sensor does: the others must
// keep reading.
#include <Adafruit_BME280.h>
#include <Arduino.h>
#include <DHT.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <Wire.h>

#include "../../virtual/check/CheckInputs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <atomic>
#include <string>

namespace
{
const uint32_t RunMs = 4500U;

Adafruit_BME280 room;
Adafruit_BME280 hall;
OneWire bus(4);
DallasTemperature probe(&bus);
DHT air(5, DHT22);

std::atomic<bool> stopping{false};
std::atomic<int> running{0};
std::atomic<int> wrong{0};
std::atomic<uint32_t> reads[5];
char firstWrong[160];
uint32_t number = 0U;

void check(int which, const char *what, float value, float a, float b, float within)
{
    ++reads[which];
    if (fabsf(value - a) <= within || fabsf(value - b) <= within) return;
    if (wrong.fetch_add(1) == 0)
        snprintf(firstWrong, sizeof(firstWrong), "%s read %.3f, not %.1f or %.1f", what, (double)value, (double)a,
                 (double)b);
}

void finished()
{
    --running;
    vTaskDelete(NULL);
}

void roomTask(void *)
{
    while (!stopping) check(0, "room (0x76)", room.readTemperature(), 24.0f, 30.0f, 0.01f);
    finished();
}

void hallTask(void *)
{
    while (!stopping) check(1, "hall (0x77)", hall.readTemperature(), 10.0f, 15.0f, 0.01f);
    finished();
}

void probeTask(void *)
{
    while (!stopping)
    {
        probe.requestTemperatures();
        check(2, "probe (DS18B20)", probe.getTempCByIndex(0), 40.0f, 45.0f, 0.01f);
    }
    finished();
}

void airTask(void *)
{
    // The DHT22 answers at most every 2 s (the library's own limit).
    while (!stopping)
    {
        check(3, "air (DHT22)", air.readHumidity(true), 40.0f, 60.0f, 0.05f);
        for (int waited = 0; waited < 2100 && !stopping; waited += 50) delay(50);
    }
    finished();
}

// An input as the board channel hands it over: true when applied.
bool input(const char *line)
{
    ++number;
    std::string payload;
    for (int shift = 0; shift < 32; shift += 8) payload.push_back((char)((number >> shift) & 0xFFU));
    payload += line;
    const std::string answer = nivaloInputsReceive(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
    return answer.size() == 5U && answer[4] == 0;
}

[[noreturn]] void end(int code, const char *words)
{
    printf("%s\n", words);
    fflush(stdout);
    _exit(code);
}

void absentTask(void *)
{
    while (!stopping)
    {
        Wire.beginTransmission(0x40);
        Wire.write((uint8_t)0x00);
        if (Wire.endTransmission(false) == 0U) end(1, "FAILED: 0x40 answered");
        ++reads[4];
        delay(1);
    }
    finished();
}
} // namespace

void setup()
{
    if (!room.begin(0x76) || !hall.begin(0x77)) end(1, "FAILED: the BME280s aren't wired");
    probe.begin();
    probe.setResolution(9);
    if (probe.getDeviceCount() != 1U) end(1, "FAILED: the DS18B20 isn't wired");
    air.begin();
    // The first conversions in normal mode.
    delay(150);
    running = 5;
    xTaskCreate(roomTask, "room", 8192, NULL, 1, NULL);
    xTaskCreate(hallTask, "hall", 8192, NULL, 1, NULL);
    xTaskCreate(probeTask, "probe", 8192, NULL, 1, NULL);
    xTaskCreate(airTask, "air", 8192, NULL, 1, NULL);
    xTaskCreate(absentTask, "absent", 8192, NULL, 1, NULL);
    bool applied = true;
    const uint32_t started = millis();
    for (uint32_t round = 0U; millis() - started < RunMs; ++round)
    {
        const bool high = (round & 1U) != 0U;
        applied = input(high ? "set room.temperature 30 C" : "set room.temperature 24 C") && applied;
        applied = input(high ? "set hall.temperature 15 C" : "set hall.temperature 10 C") && applied;
        applied = input(high ? "set probe.temperature 45 C" : "set probe.temperature 40 C") && applied;
        applied = input(high ? "set air.humidity 60 %RH" : "set air.humidity 40 %RH") && applied;
        delay(5);
    }
    stopping = true;
    for (int waited = 0; running > 0 && waited < 5000; waited += 10) delay(10);
    char words[320];
    if (!applied) end(1, "FAILED: an input wasn't applied");
    if (running > 0) end(1, "FAILED: a task didn't finish");
    if (wrong > 0)
    {
        snprintf(words, sizeof(words), "FAILED: %d wrong readings; the first: %s", wrong.load(), firstWrong);
        end(1, words);
    }
    if (reads[0] < 100U || reads[1] < 100U || reads[2] < 10U || reads[3] < 2U || reads[4] < 100U)
    {
        snprintf(words, sizeof(words), "FAILED: too few readings: %u, %u, %u, %u, %u probes", (unsigned)reads[0],
                 (unsigned)reads[1], (unsigned)reads[2], (unsigned)reads[3], (unsigned)reads[4]);
        end(1, words);
    }
    snprintf(words, sizeof(words), "inputs tasks: ok (%u inputs; readings %u, %u, %u, %u; %u probes)",
             (unsigned)number, (unsigned)reads[0], (unsigned)reads[1], (unsigned)reads[2], (unsigned)reads[3],
             (unsigned)reads[4]);
    end(0, words);
}

void loop() {}
