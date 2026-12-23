"""Temporary (#137): the library compile check project, one PlatformIO environment per library, each building a tiny
sketch that uses it. python mklibs.py <output dir> <old|a|b> <esp32|esp32c3>; prints the environments."""
import sys
from pathlib import Path

LIBS = [
    # (key, lib_deps, includes, code in setup())
    ("pubsubclient", ["knolleary/PubSubClient@2.8"], ["WiFi.h", "PubSubClient.h"],
     "static WiFiClient net; static PubSubClient mqtt(net); mqtt.setServer(\"example.org\", 1883); mqtt.connect(\"x\"); mqtt.publish(\"t\", \"v\");"),
    ("arduinojson", ["bblanchon/ArduinoJson@6.21.6"], ["ArduinoJson.h"],
     "StaticJsonDocument<128> doc; doc[\"a\"] = 1; serializeJson(doc, Serial); deserializeJson(doc, \"{}\");"),
    ("neopixel", ["adafruit/Adafruit NeoPixel@1.15.5"], ["Adafruit_NeoPixel.h"],
     "static Adafruit_NeoPixel strip(1, 5, NEO_GRB + NEO_KHZ800); strip.begin(); strip.setPixelColor(0, strip.Color(1, 2, 3)); strip.show();"),
    ("onewire", ["paulstoffregen/OneWire@2.3.8"], ["OneWire.h"],
     "static OneWire ow(4); uint8_t a[8]; ow.reset(); ow.search(a); ow.write(0x44);"),
    ("dallastemperature", ["paulstoffregen/OneWire@2.3.8", "milesburton/DallasTemperature@4.1.0"], ["OneWire.h", "DallasTemperature.h"],
     "static OneWire ow(4); static DallasTemperature t(&ow); t.begin(); t.requestTemperatures(); Serial.println(t.getTempCByIndex(0));"),
    ("ina219", ["adafruit/Adafruit INA219@1.2.3"], ["Adafruit_INA219.h"],
     "static Adafruit_INA219 s; s.begin(); Serial.println(s.getCurrent_mA());"),
    ("bme280", ["adafruit/Adafruit BME280 Library@2.3.0"], ["Adafruit_BME280.h"],
     "static Adafruit_BME280 s; s.begin(0x76); Serial.println(s.readTemperature());"),
    ("bmp280", ["adafruit/Adafruit BMP280 Library@3.0.0"], ["Adafruit_BMP280.h"],
     "static Adafruit_BMP280 s; s.begin(0x76); Serial.println(s.readPressure());"),
    ("bme680", ["adafruit/Adafruit BME680 Library@2.0.6"], ["Adafruit_BME680.h"],
     "static Adafruit_BME680 s; s.begin(); s.performReading(); Serial.println(s.gas_resistance);"),
    ("si7021", ["adafruit/Adafruit Si7021 Library@1.5.3"], ["Adafruit_Si7021.h"],
     "static Adafruit_Si7021 s; s.begin(); Serial.println(s.readHumidity());"),
    ("sht31", ["adafruit/Adafruit SHT31 Library@2.2.2"], ["Adafruit_SHT31.h"],
     "static Adafruit_SHT31 s; s.begin(0x44); Serial.println(s.readTemperature());"),
    ("dht", ["adafruit/DHT sensor library@1.4.7"], ["DHT.h"],
     "static DHT d(4, DHT22); d.begin(); Serial.println(d.readTemperature());"),
    ("scd4x-sparkfun", ["sparkfun/SparkFun SCD4x Arduino Library@1.1.2"], ["Wire.h", "SparkFun_SCD4x_Arduino_Library.h"],
     "static SCD4x s; Wire.begin(); s.begin(); if (s.readMeasurement()) Serial.println(s.getCO2());"),
    ("scd4x-sensirion", ["sensirion/Sensirion I2C SCD4x@1.1.0"], ["Wire.h", "SensirionI2cScd4x.h"],
     "static SensirionI2cScd4x s; Wire.begin(); s.begin(Wire, SCD41_I2C_ADDR_62); uint16_t co2; float t, h; s.readMeasurement(co2, t, h);"),
    ("bh1750", ["claws/BH1750@1.3.0"], ["Wire.h", "BH1750.h"],
     "static BH1750 s; Wire.begin(); s.begin(); Serial.println(s.readLightLevel());"),
    ("vl53l0x", ["pololu/VL53L0X@1.3.1"], ["Wire.h", "VL53L0X.h"],
     "static VL53L0X s; Wire.begin(); s.init(); Serial.println(s.readRangeSingleMillimeters());"),
    ("hx711", ["bogde/HX711@0.7.5"], ["HX711.h"],
     "static HX711 s; s.begin(4, 5); Serial.println(s.read());"),
    ("ads1x15", ["adafruit/Adafruit ADS1X15@2.6.2"], ["Adafruit_ADS1X15.h"],
     "static Adafruit_ADS1115 s; s.begin(); Serial.println(s.readADC_SingleEnded(0));"),
    ("ssd1306", ["adafruit/Adafruit GFX Library@2.0.1", "adafruit/Adafruit SSD1306@2.5.18"], ["Wire.h", "Adafruit_GFX.h", "Adafruit_SSD1306.h"],
     "static Adafruit_SSD1306 d(128, 64, &Wire, -1); d.begin(SSD1306_SWITCHCAPVCC, 0x3C); d.clearDisplay(); d.println(\"x\"); d.display();"),
    ("esp32servo", ["madhephaestus/ESP32Servo@6.0.0"], ["ESP32Servo.h"],
     "static Servo s; s.attach(4); s.write(90);"),
    # Common libraries that use chip drivers or the network stack directly.
    ("fastled", ["fastled/FastLED@3.10.10"], ["FastLED.h"],
     "static CRGB leds[4]; FastLED.addLeds<WS2812B, 5, GRB>(leds, 4); leds[0] = CRGB::Red; FastLED.show();"),
    ("irremote", ["crankyoldgit/IRremoteESP8266@2.9.0"], ["IRremoteESP8266.h", "IRrecv.h", "IRsend.h"],
     "static IRrecv r(4); static IRsend s(5); r.enableIRIn(); s.begin(); s.sendNEC(0x20DF10EF); decode_results d; if (r.decode(&d)) r.resume();"),
    ("tft-espi", ["bodmer/TFT_eSPI@2.5.43"], ["TFT_eSPI.h"],
     "static TFT_eSPI t; t.init(); t.fillScreen(TFT_BLACK); t.drawString(\"x\", 0, 0);"),
    ("u8g2", ["olikraus/U8g2@2.36.18"], ["U8g2lib.h"],
     "static U8G2_SSD1306_128X64_NONAME_F_HW_I2C u(U8G2_R0); u.begin(); u.clearBuffer(); u.drawStr(0, 10, \"x\"); u.sendBuffer();"),
    ("esp32encoder", ["madhephaestus/ESP32Encoder@6.0.0"], ["ESP32Encoder.h"],
     "static ESP32Encoder e; e.attachHalfQuad(4, 5); Serial.println((long)e.getCount());"),
    ("asyncwebserver", ["esp32async/AsyncTCP@3.6.1", "esp32async/ESPAsyncWebServer@3.12.1"], ["WiFi.h", "ESPAsyncWebServer.h"],
     "static AsyncWebServer w(80); w.on(\"/\", HTTP_GET, [](AsyncWebServerRequest *r) { r->send(200, \"text/plain\", \"x\"); }); w.begin();"),
    ("mpu6050", ["adafruit/Adafruit MPU6050@2.2.9"], ["Adafruit_MPU6050.h"],
     "static Adafruit_MPU6050 m; m.begin(); sensors_event_t a, g, t; m.getEvent(&a, &g, &t);"),
    ("liquidcrystal-i2c", ["marcoschwartz/LiquidCrystal_I2C@1.1.4"], ["LiquidCrystal_I2C.h"],
     "static LiquidCrystal_I2C l(0x27, 16, 2); l.init(); l.backlight(); l.print(\"x\");"),
    ("pca9685", ["adafruit/Adafruit PWM Servo Driver Library@3.0.3"], ["Adafruit_PWMServoDriver.h"],
     "static Adafruit_PWMServoDriver p; p.begin(); p.setPWM(0, 0, 300);"),
    ("mfrc522", ["miguelbalboa/MFRC522@1.4.12"], ["SPI.h", "MFRC522.h"],
     "static MFRC522 r(5, 4); SPI.begin(); r.PCD_Init(); r.PICC_IsNewCardPresent();"),
    ("radiolib", ["jgromes/RadioLib@8.0.0"], ["RadioLib.h"],
     "static SX1276 radio = new Module(5, 4, 6, 7); radio.begin(868.0); radio.transmit(\"x\");"),
    ("nimble", ["h2zero/NimBLE-Arduino@2.6.1"], ["NimBLEDevice.h"],
     "NimBLEDevice::init(\"x\"); NimBLEServer *s = NimBLEDevice::createServer(); s->start();"),
    ("arduinojson7", ["bblanchon/ArduinoJson@7.4.3"], ["ArduinoJson.h"],
     "JsonDocument doc; doc[\"a\"] = 1; serializeJson(doc, Serial);"),
    ("wifimanager", ["tzapu/WiFiManager@2.0.17"], ["WiFiManager.h"],
     "static WiFiManager m; m.autoConnect(\"x\");"),
]

CHIPS = {"esp32": "esp32dev", "esp32c3": "esp32-c3-devkitm-1"}


def main():
    out, core, only = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
    platform = {"old": "espressif32@7.0.1\nplatform_packages = platformio/framework-arduinoespressif32 @ 3.20017.241212+sha.dcc1105b",
                "a": "https://github.com/pioarduino/platform-espressif32/releases/download/55.03.313/platform-espressif32.zip",
                "b": "https://github.com/pioarduino/platform-espressif32/releases/download/61.04.00/platform-espressif32.zip"}[core]
    (out / "src").mkdir(parents=True, exist_ok=True)
    ini = ["[env]", f"platform = {platform}", "framework = arduino", "board_build.flash_mode = dio",
           "board_build.f_flash = 80000000L", "board_build.arduino.memory_type = dio_qspi",
           "board_build.partitions = min_spiffs.csv", "board_upload.flash_size = 4MB", ""]
    for key, deps, includes, code in LIBS:
        src = "".join(f"#include <{h}>\n" for h in ["Arduino.h"] + includes)
        src += f"\nvoid setup()\n{{\n    Serial.begin(115200);\n    {code}\n}}\n\nvoid loop() {{}}\n"
        (out / "src" / f"{key}.cpp").write_text(src, encoding="utf-8")
        for chip, board in CHIPS.items():
            if chip != only:
                continue
            ini += [f"[env:{key}-{chip}]", f"board = {board}", "lib_deps =", *[f"    {d}" for d in deps],
                    f"build_src_filter = +<{key}.cpp>", ""]
    (out / "platformio.ini").write_text("\n".join(ini), encoding="utf-8")
    print(" ".join(f"{key}-{only}" for key, *_ in LIBS))


if __name__ == "__main__":
    main()
