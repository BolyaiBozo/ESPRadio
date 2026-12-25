// VFD teszt - ESP32-WROOM-32U, 5x CD4094B (U5..U9), ULN2003 szintillesztő (invertál)
//
// Soros kapcsolat nélkül is működik: bekapcsolás után magától ismétli a tesztet:
//   2,5 s minden szegmens be, 1 s sötét, majd mind a 40 kimenet egyesével (0,7 s),
//   1 s sötét, számjegy/csoport teszt, és elölről.
// A BOOT gomb (GPIO 0), az enkóder gombja (GPIO 39) vagy bármely soros karakter
// leállítja az automatikát, utána minden gombnyomás a következő kimenetet kapcsolja be.
//
// Soros monitor: 115200 baud. Parancsok (egy karakter, küldés után):
//   n  következő szegmens      p  előző szegmens
//   t  automatikus átfutás     8  számjegy- és csoportteszt
//   a  minden világít          c  minden kikapcsol
//   b  fényerő-teszt (OE PWM)  ?  súgó

#include <Arduino.h>

// ---------- Lábak ----------
#define PIN_DATA 23
#define PIN_CLK  18
#define PIN_STB   5
#define PIN_OE   19
#define PIN_BTN   0            // a panel BOOT gombja (aktív alacsony)
#define PIN_ENC_SW 39          // az enkóder gombja (csak bemenet, külső 10k felhúzóval)
// 1: bekapcsolás után magától indul az automatikus teszt; 0: gombnyomásra lépked (kézi mód)
#define AUTO_START 1

// ---------- Beállítások ----------
// 1: a CD4094 kimenet magas szintje világítja a szegmenst (anódvezérlés)
#define SEGMENT_ACTIVE_HIGH 1
// 1: az U5 az első (ennek a DATA bemenete az ESP felé néz), ezért az U9 biteit kell elsőnek küldeni
#define SEND_U9_FIRST 1
#define STEP_MS 700            // automatikus átfutás lépésideje

#define NCHIPS 5
#define NBITS  (NCHIPS * 8)

// Kimenet-sorrend: index = chip*8 + (Qn-1). U5 = 0..7, U6 = 8..15, ... U9 = 32..39
static const char* const LABELS[NBITS] = {
  "S7", "S6", "S5", "S4", "AM", "S1", "S2", "S3",        // U5 Q1..Q8
  "N1", "2a", "2g", "2f", "2b", "2c", "2d", "2e",        // U6
  "3a", "3g", "3f", "3e", "4a", "3b", "3c", "3d",        // U7
  "4g", "4f", "4e", "4d", "5g", "5a", "4b", "4c",        // U8
  "5f", "5e", "5d", "5c", "FM", "dp", "5b", nullptr      // U9 (Q8 nincs bekötve)
};

static uint64_t frame = 0;
static int cur = -1;

// ---------- OE / fényerő ----------
// ESP LOW  -> ULN kimenet magas -> CD4094 OE magas -> kimenetek engedélyezve
// ESP HIGH -> kimenetek tiltva
static void oeInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_OE, 2000, 8);
#else
  ledcSetup(0, 2000, 8);
  ledcAttachPin(PIN_OE, 0);
#endif
}

static void setBrightness(uint8_t b) {      // 0 = sötét, 255 = teljes fényerő
  uint8_t duty = 255 - b;                   // a ULN invertál
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PIN_OE, duty);
#else
  ledcWrite(0, duty);
#endif
}

// ---------- 40 bit kiírása ----------
static inline void clkPulse() {
  digitalWrite(PIN_CLK, LOW);               // ULN után a 4094 CLK emelkedik -> léptetés
  delayMicroseconds(2);
  digitalWrite(PIN_CLK, HIGH);
  delayMicroseconds(2);
}

static void shiftBit(bool bit) {
  if (!SEGMENT_ACTIVE_HIGH) bit = !bit;
  digitalWrite(PIN_DATA, bit ? LOW : HIGH); // ULN invertál
  delayMicroseconds(2);
  clkPulse();
}

static void vfdWrite(uint64_t f) {
#if SEND_U9_FIRST
  for (int i = NBITS - 1; i >= 0; i--) shiftBit((f >> i) & 1);
#else
  for (int i = 0; i < NBITS; i++) shiftBit((f >> i) & 1);
#endif
  digitalWrite(PIN_STB, LOW);               // ULN után STB magas -> latch
  delayMicroseconds(5);
  digitalWrite(PIN_STB, HIGH);
  frame = f;
}

// ---------- Segédfüggvények ----------
static uint64_t bitOfLabel(const char* l) {
  for (int i = 0; i < NBITS; i++)
    if (LABELS[i] && strcmp(LABELS[i], l) == 0) return 1ULL << i;
  return 0;
}

static void describe(int i) {
  const char* l = LABELS[i];
  Serial.printf("[%2d] U%d Q%d -> %s\n", i, 5 + i / 8, i % 8 + 1, l ? l : "(nincs kiosztva)");
}

static void showOne(int i) {
  cur = i;
  vfdWrite(1ULL << i);
  describe(i);
}

static bool autoMode = AUTO_START;

static bool buttonPressed() {
  if (digitalRead(PIN_BTN) != LOW && digitalRead(PIN_ENC_SW) != LOW) return false;
  delay(30);
  while (digitalRead(PIN_BTN) == LOW || digitalRead(PIN_ENC_SW) == LOW) delay(5);
  return true;
}

static bool abortRequested() {
  bool req = false;
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    req = true;
  }
  if (buttonPressed()) req = true;
  if (req) {
    autoMode = false;
    Serial.println("Megszakítva (kézi mód).");
  }
  return req;
}

static void autoRun() {
  Serial.println("Automatikus átfutás (bármely karakter megszakítja)...");
  for (int i = 0; i < NBITS; i++) {
    showOne(i);
    uint32_t t = millis();
    while (millis() - t < STEP_MS) {
      if (abortRequested()) return;
      delay(10);
    }
  }
  vfdWrite(0);
  Serial.println("Kész.");
}

static bool hold(const char* name, uint64_t f, uint32_t ms = 1200) {
  Serial.printf("%s\n", name);
  vfdWrite(f);
  uint32_t t = millis();
  while (millis() - t < ms) {
    if (abortRequested()) return false;
    delay(10);
  }
  return true;
}

static uint64_t digitMask(char d) {
  uint64_t m = 0;
  char buf[3] = {d, 'a', 0};
  for (char s = 'a'; s <= 'g'; s++) { buf[1] = s; m |= bitOfLabel(buf); }
  return m;
}

static void groupTest() {
  Serial.println("Számjegy- és csoportteszt (bármely karakter megszakítja)...");
  if (!hold("2. számjegy (8)", digitMask('2'))) return;
  if (!hold("3. számjegy (8)", digitMask('3'))) return;
  if (!hold("4. számjegy (8)", digitMask('4'))) return;
  if (!hold("5. számjegy (8)", digitMask('5'))) return;
  if (!hold("N1 (a vezető 1-es)", bitOfLabel("N1"))) return;
  if (!hold("dp (tizedespont)", bitOfLabel("dp"))) return;
  uint64_t s = 0;
  char buf[3] = {'S', '0', 0};
  for (char k = '1'; k <= '7'; k++) { buf[1] = k; s |= bitOfLabel(buf); }
  if (!hold("S1..S7 (jelerősség kockák)", s)) return;
  if (!hold("AM", bitOfLabel("AM"))) return;
  if (!hold("FM", bitOfLabel("FM"))) return;
  uint64_t all = 0;
  for (int i = 0; i < NBITS; i++) if (LABELS[i]) all |= 1ULL << i;
  hold("Minden szegmens", all, 2000);
  vfdWrite(0);
  Serial.println("Kész.");
}

static void brightnessTest() {
  Serial.println("Fényerő-teszt (OE PWM), mindent bekapcsolva...");
  uint64_t all = 0;
  for (int i = 0; i < NBITS; i++) if (LABELS[i]) all |= 1ULL << i;
  vfdWrite(all);
  for (int rep = 0; rep < 2; rep++) {
    for (int b = 0; b <= 255; b += 5) { setBrightness(b); delay(25); if (abortRequested()) { setBrightness(255); return; } }
    for (int b = 255; b >= 0; b -= 5) { setBrightness(b); delay(25); if (abortRequested()) { setBrightness(255); return; } }
  }
  setBrightness(255);
  vfdWrite(0);
  Serial.println("Kész.");
}

static uint64_t allMask() {
  uint64_t all = 0;
  for (int i = 0; i < NBITS; i++) if (LABELS[i]) all |= 1ULL << i;
  return all;
}

static void autoCycle() {
  if (!hold("Minden szegmens be", allMask(), 2500)) return;
  if (!hold("Minden ki", 0, 1000)) return;
  autoRun();
  if (!autoMode) return;
  if (!hold("Minden ki", 0, 1000)) return;
  groupTest();
  if (!autoMode) return;
  hold("Minden ki", 0, 1500);
}

static void help() {
  Serial.println("\nVFD teszt. Parancsok:");
  Serial.println("  n következő  p előző  t átfutás  8 csoportteszt");
  Serial.println("  a mind be  c mind ki  b fényerő  ? súgó");
}

// ---------- Arduino ----------
void setup() {
  Serial.begin(115200);
  // nyugalmi szintek (a ULN invertál): CLK/STB/DATA magas ESP-oldalon, OE tiltva
  pinMode(PIN_DATA, OUTPUT); digitalWrite(PIN_DATA, HIGH);
  pinMode(PIN_CLK,  OUTPUT); digitalWrite(PIN_CLK,  HIGH);
  pinMode(PIN_STB,  OUTPUT); digitalWrite(PIN_STB,  HIGH);
  pinMode(PIN_OE,   OUTPUT); digitalWrite(PIN_OE,   HIGH);
  oeInit();
  setBrightness(0);
  vfdWrite(0);              // shift regiszterek és tároló törlése
  setBrightness(255);       // kimenetek engedélyezése
  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_ENC_SW, INPUT);     // a GPIO 39-nek nincs belső felhúzója
  help();
}

void loop() {
  if (autoMode) { autoCycle(); return; }
  if (buttonPressed()) { showOne((cur + 1) % NBITS); return; }
  if (!Serial.available()) return;
  char c = Serial.read();
  switch (c) {
    case 'n': showOne((cur + 1) % NBITS); break;
    case 'p': showOne((cur + NBITS - 1) % NBITS); break;
    case 't': autoRun(); break;
    case '8': groupTest(); break;
    case 'a': {
      uint64_t all = 0;
      for (int i = 0; i < NBITS; i++) if (LABELS[i]) all |= 1ULL << i;
      vfdWrite(all);
      Serial.println("Minden szegmens be.");
      break;
    }
    case 'c': vfdWrite(0); cur = -1; Serial.println("Minden ki."); break;
    case 'b': brightnessTest(); break;
    case '?': help(); break;
    default: break;
  }
}
