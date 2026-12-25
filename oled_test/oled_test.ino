// OLED diagnosztika - SSD1309 2.42" SPI modul, ESP32
// Elobb lassan billegteti a lab jeleket (muszerrel merheto), majd kiprobal
// 4 kijelzo-vezerlo tipust egymas utan. Amelyik megjeleniti a feliratot, azt kell hasznalni.
//
// Bekotes: SCK=14 (modul D0), MOSI=13 (modul D1), CS=16, DC=17, RES=4

#include <Arduino.h>
#include <U8g2lib.h>

#define PIN_SCK  14
#define PIN_MOSI 13
#define PIN_CS   16
#define PIN_DC   17
#define PIN_RST   4

#define DO_PIN_TEST 1   // 1: eloszor a labak billegtetese (kb. 20 s)

U8G2_SSD1309_128X64_NONAME2_F_4W_SW_SPI a(U8G2_R0, PIN_SCK, PIN_MOSI, PIN_CS, PIN_DC, PIN_RST);
U8G2_SSD1309_128X64_NONAME0_F_4W_SW_SPI b(U8G2_R0, PIN_SCK, PIN_MOSI, PIN_CS, PIN_DC, PIN_RST);
U8G2_SSD1306_128X64_NONAME_F_4W_SW_SPI  c(U8G2_R0, PIN_SCK, PIN_MOSI, PIN_CS, PIN_DC, PIN_RST);
U8G2_SH1106_128X64_NONAME_F_4W_SW_SPI   d(U8G2_R0, PIN_SCK, PIN_MOSI, PIN_CS, PIN_DC, PIN_RST);

static void pinTest() {
  const int pins[5] = {PIN_SCK, PIN_MOSI, PIN_RST, PIN_DC, PIN_CS};
  const char* names[5] = {"SCK  (GPIO14, modul D0)", "MOSI (GPIO13, modul D1)",
                          "RES  (GPIO4)", "DC   (GPIO17)", "CS   (GPIO16)"};
  Serial.println("--- Labteszt: minden lab 3 s magas, 3 s alacsony ---");
  for (int i = 0; i < 5; i++) {
    pinMode(pins[i], OUTPUT);
    Serial.printf("%s: MAGAS (kb. 3,3 V)\n", names[i]);
    digitalWrite(pins[i], HIGH); delay(3000);
    Serial.printf("%s: ALACSONY (kb. 0 V)\n", names[i]);
    digitalWrite(pins[i], LOW);  delay(3000);
    digitalWrite(pins[i], HIGH);
  }
}

static void tryDisplay(U8G2& u, const char* name) {
  Serial.printf("Kijelzo tipus: %s\n", name);
  u.begin();
  u.setPowerSave(0);
  u.setContrast(255);
  u.setFont(u8g2_font_6x10_tr);
  u.clearBuffer();
  u.drawFrame(0, 0, 128, 64);
  u.drawStr(8, 20, name);
  u.drawStr(8, 40, "OLED OK?");
  u.sendBuffer();
  delay(5000);
}

void setup() {
  Serial.begin(115200);
  delay(500);
#if DO_PIN_TEST
  pinTest();
#endif
}

void loop() {
  tryDisplay(a, "SSD1309 NONAME2");
  tryDisplay(b, "SSD1309 NONAME0");
  tryDisplay(c, "SSD1306");
  tryDisplay(d, "SH1106");
}
