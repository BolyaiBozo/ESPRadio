// Hardver teszt - ESP32-WROOM-32U radio panel
//  - VFD: 5x CD4094B (U5..U9) ULN2003-on at (invertal), szegmensenkenti atfutas
//  - OLED: SSD1309 2.42" SPI (U8g2 konyvtar kell!), eloben mutatja az enkoder, gombok, IR allapotat
//
// Soros kapcsolat nelkul is mukodik: bekapcsolas utan magatol ismetli a VFD tesztet.
// BOOT gomb (GPIO 0), enkoder gomb (GPIO 39) vagy barmely soros karakter leallitja az
// automatikat, utana minden gombnyomas a kovetkezo kimenetet kapcsolja be.
//
// Hibakereses: USE_VFD / USE_OLED 0-ra allitasaval kulon is tesztelheto a ket resz.
//
// Soros monitor 115200 baud. Parancsok: n kov | p elozo | t atfutas | 8 csoportteszt |
//   a mind be | c mind ki | b fenyero | ? sugo

#include <Arduino.h>

// ---------- Kapcsolok ----------
#define USE_VFD   1
#define USE_OLED  1
#define AUTO_START 1           // 1: magatol indul, 0: gombnyomasra lepked
#define SEGMENT_ACTIVE_HIGH 1  // 1: a 4094 kimenet magas szintje vilagit
#define SEND_U9_FIRST 1        // 1: az U5 az elso chip (DATA ide megy), az U9 bitjei mennek elsonek
#define BIT_US   20            // lepesido a VFD lancon (mikroszekundum), lassu = biztos
#define STEP_MS 700

// ---------- Labak ----------
#define PIN_DATA 23
#define PIN_CLK  18
#define PIN_STB   5
#define PIN_OE   19

#define PIN_OLED_CS   16
#define PIN_OLED_MOSI 13
#define PIN_OLED_SCK  14
#define PIN_OLED_DC   17
#define PIN_OLED_RST   4

#define PIN_ENC_A  34
#define PIN_ENC_B  35
#define PIN_ENC_SW 39
#define PIN_IR     36
#define PIN_BTN     0

#if USE_OLED
#include <U8g2lib.h>
// Ha a kijelzo marad ures/zavaros, probald a NONAME0 valtozatot is.
U8G2_SSD1309_128X64_NONAME2_F_4W_SW_SPI u8g2(U8G2_R0, PIN_OLED_SCK, PIN_OLED_MOSI,
                                              PIN_OLED_CS, PIN_OLED_DC, PIN_OLED_RST);
#endif

#define NCHIPS 5
#define NBITS  (NCHIPS * 8)

// index = chip*8 + (Qn-1). U5 = 0..7, U6 = 8..15, ... U9 = 32..39
static const char* const LABELS[NBITS] = {
  "S7", "S6", "S5", "S4", "S3", "S2", "S1", "AM",        // U5
  "N1", "2a", "2g", "2f", "2e", "2d", "2c", "2b",        // U6
  "3a", "3g", "3f", "3e", "3d", "3c", "3b", "4a",        // U7
  "4g", "4f", "4e", "4d", "4c", "4b", "5a", "5g",        // U8
  "5f", "5e", "5d", "5c", nullptr, "5b", "dp", "FM"      // U9 (Q5 nincs bekotve)
};
// A VFD szegmensbetui szamjegyenkent: a = bal also, b = also, c = jobb also,
// d = jobb felso, e = felso, f = bal felso, g = kozepso.

static uint64_t frame = 0;
static int cur = -1;
static bool autoMode = AUTO_START;
static char info[24] = "-";

// ---------- Enkoder / IR megszakitasok ----------
static volatile int32_t  encPos = 0;
static volatile uint32_t encErr = 0;
static volatile uint32_t irEdges = 0;
static volatile uint8_t  encPrev = 0;
static const int8_t ENC_TAB[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};

void IRAM_ATTR encIsr() {
  uint8_t s = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
  int8_t d = ENC_TAB[(encPrev << 2) | s];
  if (d == 0 && s != encPrev) encErr++;     // ervenytelen atmenet (pergés, vagy A-B rovidzar)
  else encPos += d;
  encPrev = s;
}
void IRAM_ATTR irIsr() { irEdges++; }

// ---------- Szolgaltatas: gombszamlalok + OLED frissites ----------
static uint32_t swCount = 0, btCount = 0;

static void service() {
  static uint8_t lastSw = 1, lastBt = 1;
  static uint32_t swT = 0, btT = 0, drawT = 0;
  uint32_t now = millis();
  uint8_t sw = digitalRead(PIN_ENC_SW), bt = digitalRead(PIN_BTN);
  if (sw != lastSw && now - swT > 20) { if (!sw) swCount++; lastSw = sw; swT = now; }
  if (bt != lastBt && now - btT > 20) { if (!bt) btCount++; lastBt = bt; btT = now; }
#if USE_OLED
  if (now - drawT < 100) return;
  drawT = now;
  char l[32];
  u8g2.clearBuffer();
  snprintf(l, sizeof l, "A%d B%d SW%d BT%d IR%d", digitalRead(PIN_ENC_A), digitalRead(PIN_ENC_B),
           sw, bt, digitalRead(PIN_IR));
  u8g2.drawStr(0, 10, l);
  snprintf(l, sizeof l, "ENC %ld /4:%ld E:%lu", (long)encPos, (long)(encPos / 4), (unsigned long)encErr);
  u8g2.drawStr(0, 21, l);
  snprintf(l, sizeof l, "SW:%lu BT:%lu IRe:%lu", (unsigned long)swCount, (unsigned long)btCount,
           (unsigned long)irEdges);
  u8g2.drawStr(0, 32, l);
  snprintf(l, sizeof l, "VFD %s", autoMode ? "AUTO" : "KEZI");
  u8g2.drawStr(0, 43, l);
  u8g2.drawStr(0, 54, info);
  u8g2.sendBuffer();
#endif
}

// ---------- OE / fenyero ----------
// ESP LOW -> ULN kimenet magas -> CD4094 OE magas -> kimenetek engedelyezve
static void oeInit() {
#if USE_VFD
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_OE, 2000, 8);
#else
  ledcSetup(0, 2000, 8);
  ledcAttachPin(PIN_OE, 0);
#endif
#endif
}

static void setBrightness(uint8_t b) {      // 0 = sotet, 255 = teljes
#if USE_VFD
  uint8_t duty = 255 - b;                   // a ULN invertal
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PIN_OE, duty);
#else
  ledcWrite(0, duty);
#endif
#endif
}

// ---------- 40 bit kiirasa ----------
static inline void clkPulse() {
  digitalWrite(PIN_CLK, LOW);               // ULN utan a 4094 CLK emelkedik -> leptetes
  delayMicroseconds(BIT_US);
  digitalWrite(PIN_CLK, HIGH);
  delayMicroseconds(BIT_US);
}

static void shiftBit(bool bit) {
  if (!SEGMENT_ACTIVE_HIGH) bit = !bit;
  digitalWrite(PIN_DATA, bit ? LOW : HIGH); // ULN invertal
  delayMicroseconds(BIT_US);
  clkPulse();
}

static void vfdWrite(uint64_t f) {
#if USE_VFD
#if SEND_U9_FIRST
  for (int i = NBITS - 1; i >= 0; i--) shiftBit((f >> i) & 1);
#else
  for (int i = 0; i < NBITS; i++) shiftBit((f >> i) & 1);
#endif
  digitalWrite(PIN_STB, LOW);               // ULN utan STB magas -> latch
  delayMicroseconds(BIT_US);
  digitalWrite(PIN_STB, HIGH);
#endif
  frame = f;
}

// ---------- Segedfuggvenyek ----------
static uint64_t bitOfLabel(const char* l) {
  for (int i = 0; i < NBITS; i++)
    if (LABELS[i] && strcmp(LABELS[i], l) == 0) return 1ULL << i;
  return 0;
}

static uint64_t allMask() {
  uint64_t all = 0;
  for (int i = 0; i < NBITS; i++) if (LABELS[i]) all |= 1ULL << i;
  return all;
}

static void showOne(int i) {
  cur = i;
  vfdWrite(1ULL << i);
  const char* l = LABELS[i];
  snprintf(info, sizeof info, "[%d] U%d Q%d %s", i, 5 + i / 8, i % 8 + 1, l ? l : "(nincs)");
  Serial.printf("%s\n", info);
}

static bool buttonPressed() {
  if (digitalRead(PIN_BTN) != LOW && digitalRead(PIN_ENC_SW) != LOW) return false;
  delay(30);
  while (digitalRead(PIN_BTN) == LOW || digitalRead(PIN_ENC_SW) == LOW) { service(); delay(5); }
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
    Serial.println("Megszakitva (kezi mod).");
  }
  return req;
}

static bool wait(uint32_t ms) {             // false, ha megszakitottak
  uint32_t t = millis();
  while (millis() - t < ms) {
    if (abortRequested()) return false;
    service();
    delay(10);
  }
  return true;
}

static bool hold(const char* name, uint64_t f, uint32_t ms = 1200) {
  Serial.printf("%s\n", name);
  snprintf(info, sizeof info, "%s", name);
  vfdWrite(f);
  return wait(ms);
}

static void autoRun() {
  Serial.println("Atfutas (barmely gomb/karakter megszakitja)...");
  for (int i = 0; i < NBITS; i++) {
    showOne(i);
    if (!wait(STEP_MS)) return;
  }
  vfdWrite(0);
}

static uint64_t digitMask(char d) {
  uint64_t m = 0;
  char buf[3] = {d, 'a', 0};
  for (char s = 'a'; s <= 'g'; s++) { buf[1] = s; m |= bitOfLabel(buf); }
  return m;
}

// szabvanyos 7-szegmens (a=felso, b=jobb felso, c=jobb also, d=also, e=bal also, f=bal felso, g=kozepso)
// -> a VFD betui (lasd fent): felso=e, jobb felso=d, jobb also=c, also=b, bal also=a, bal felso=f, kozepso=g
static const char* const STD2USER = "edcbafg";
static const char* const DIGITS_STD[10] = {"abcdef", "bc", "abdeg", "abcdg", "bcfg",
                                           "acdfg", "acdefg", "abc", "abcdefg", "abcdfg"};

static uint64_t digitValueMask(int pos, int val) {   // pos: 2..5
  uint64_t m = 0;
  char buf[3] = {(char)('0' + pos), 'a', 0};
  for (const char* p = DIGITS_STD[val]; *p; p++) {
    buf[1] = STD2USER[*p - 'a'];
    m |= bitOfLabel(buf);
  }
  return m;
}

static void numberTest() {
  char name[24];
  for (int v = 0; v <= 9; v++) {
    uint64_t m = 0;
    for (int pos = 2; pos <= 5; pos++) m |= digitValueMask(pos, v);
    snprintf(name, sizeof name, "szamjegyek %d%d%d%d", v, v, v, v);
    if (!hold(name, m, 700)) return;
  }
  uint64_t m = digitValueMask(2, 9) | digitValueMask(3, 8) | bitOfLabel("dp") |
               digitValueMask(4, 1) | digitValueMask(5, 0);
  if (!hold("minta 98.10", m, 1500)) return;
  m = bitOfLabel("N1") | digitValueMask(2, 0) | digitValueMask(3, 4) | bitOfLabel("dp") |
      digitValueMask(4, 8) | digitValueMask(5, 0);
  hold("minta 104.80", m, 1500);
}

static void groupTest() {
  if (!hold("2. szamjegy (8)", digitMask('2'))) return;
  if (!hold("3. szamjegy (8)", digitMask('3'))) return;
  if (!hold("4. szamjegy (8)", digitMask('4'))) return;
  if (!hold("5. szamjegy (8)", digitMask('5'))) return;
  if (!hold("N1 (vezeto 1-es)", bitOfLabel("N1"))) return;
  if (!hold("dp", bitOfLabel("dp"))) return;
  uint64_t s = 0;
  char buf[3] = {'S', '0', 0};
  for (char k = '1'; k <= '7'; k++) { buf[1] = k; s |= bitOfLabel(buf); }
  if (!hold("S1..S7", s)) return;
  if (!hold("AM", bitOfLabel("AM"))) return;
  if (!hold("FM", bitOfLabel("FM"))) return;
  hold("Minden szegmens", allMask(), 2000);
  if (autoMode) vfdWrite(0);
}

static void brightnessTest() {
  Serial.println("Fenyero-teszt (OE PWM)...");
  snprintf(info, sizeof info, "fenyero teszt");
  vfdWrite(allMask());
  for (int rep = 0; rep < 2; rep++) {
    for (int b = 0; b <= 255; b += 5) { setBrightness(b); service(); delay(25); if (abortRequested()) { setBrightness(255); return; } }
    for (int b = 255; b >= 0; b -= 5) { setBrightness(b); service(); delay(25); if (abortRequested()) { setBrightness(255); return; } }
  }
  setBrightness(255);
  vfdWrite(0);
}

static void autoCycle() {
  if (!hold("Minden szegmens be", allMask(), 2500)) return;
  if (!hold("Minden ki", 0, 1000)) return;
  autoRun();
  if (!autoMode) return;
  if (!hold("Minden ki", 0, 1000)) return;
  groupTest();
  if (!autoMode) return;
  if (!hold("Minden ki", 0, 800)) return;
  numberTest();
  if (!autoMode) return;
  hold("Minden ki", 0, 1500);
}

static void help() {
  Serial.println("\nHW teszt. Parancsok:");
  Serial.println("  n kovetkezo  p elozo  t atfutas  8 csoportteszt  d szamok");
  Serial.println("  a mind be  c mind ki  b fenyero  ? sugo");
}

// ---------- Arduino ----------
void setup() {
  Serial.begin(115200);
#if USE_VFD
  // nyugalmi szintek (a ULN invertal): CLK/STB/DATA magas ESP-oldalon, OE tiltva
  pinMode(PIN_DATA, OUTPUT); digitalWrite(PIN_DATA, HIGH);
  pinMode(PIN_CLK,  OUTPUT); digitalWrite(PIN_CLK,  HIGH);
  pinMode(PIN_STB,  OUTPUT); digitalWrite(PIN_STB,  HIGH);
  pinMode(PIN_OE,   OUTPUT); digitalWrite(PIN_OE,   HIGH);
  oeInit();
  setBrightness(0);
  vfdWrite(0);              // shift regiszterek es tarolo torlese
  setBrightness(255);       // kimenetek engedelyezese
#endif
  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_ENC_SW, INPUT);   // GPIO 34/35/36/39: nincs belso felhuzo, kulso kell
  pinMode(PIN_ENC_A, INPUT);
  pinMode(PIN_ENC_B, INPUT);
  pinMode(PIN_IR, INPUT);
  encPrev = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_IR), irIsr, CHANGE);
#if USE_OLED
  u8g2.begin();
  u8g2.setFont(u8g2_font_6x10_tr);
#endif
  help();
}

void loop() {
  service();
  if (autoMode) { autoCycle(); return; }
  if (buttonPressed()) { showOne((cur + 1) % NBITS); return; }
  if (!Serial.available()) return;
  char c = Serial.read();
  switch (c) {
    case 'n': showOne((cur + 1) % NBITS); break;
    case 'p': showOne((cur + NBITS - 1) % NBITS); break;
    case 't': autoRun(); break;
    case '8': groupTest(); break;
    case 'd': numberTest(); break;
    case 'a': vfdWrite(allMask()); snprintf(info, sizeof info, "minden be"); Serial.println("Minden szegmens be."); break;
    case 'c': vfdWrite(0); cur = -1; snprintf(info, sizeof info, "minden ki"); Serial.println("Minden ki."); break;
    case 'b': brightnessTest(); break;
    case '?': help(); break;
    default: break;
  }
}
