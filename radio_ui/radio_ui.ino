// Radio felulet - ESP32-WROOM-32U, SSD1309 OLED (SPI), 5x CD4094B VFD, enkoder, TEF6686 (I2C)
//
// TEF6686: indulaskor betolti a gyari patchet (tef6686_patch.h), majd FM/AM hangolas, jelszint,
// stereo jelzes es RDS (PS nev) a tenyleges chipbol. TEF nelkul szimulalt jelszinttel megy, es az
// OLED RDS-soraban jelzi, hogy nincs TEF.
//
// Kezeles:
//   enkoder forgatas      hangolas (gyors forgatasnal nagyobb lepes)
//   fel / le gomb (panel) hangero +/- (tartva ismetel), a hangero az OLED-en az FM felirat alatt
//   enkoder gomb          rovid: FM/AM valtas, hosszu (0,7 s): hibakereso oldal
//   BOOT gomb (GPIO 0)    FM/AM valtas
//   tavvezerlo (VS1838, NEC/Samsung): az utolso gomb kodja 2 mp-ig a "FM [STEREO]" helyen,
//                         a hibakereso oldalon es a soros monitoron latszik
// Soros monitor (115200): i = I2C keresés, d = hibakereso oldal, m = FM/AM valtas,
//                         t = TEF allapot kiirasa, r = TEF ujrainditasa (patch ujratoltese)
// Szukseges konyvtar: U8g2

#include <Arduino.h>
#include <string.h>
#include <Wire.h>
#include <Preferences.h>
#include <U8g2lib.h>
#include "tef6686_patch.h"

// ---------- Lábak ----------
#define PIN_DATA 23
#define PIN_CLK  18
#define PIN_STB   5
#define PIN_OE   19

#define PIN_OLED_CS   16
#define PIN_OLED_MOSI 13
#define PIN_OLED_SCK  14
#define PIN_OLED_DC   17
#define PIN_OLED_RST   4

#define PIN_SDA 21
#define PIN_SCL 22
#define TEF_ADDR 0x64

#define PIN_ENC_A  34
#define PIN_ENC_B  35
#define PIN_ENC_SW 39
#define PIN_IR     36
#define PIN_BTN     0

// ---------- Beallitasok ----------
#define SEGMENT_ACTIVE_HIGH 1
#define SEND_U9_FIRST 1
#define BIT_US 10

#define FM_MIN 8750            // 10 kHz egysegben (87.50 MHz)
#define FM_MAX 10800
#define FM_STEP 10             // 100 kHz
#define AM_MIN 531             // kHz
#define AM_MAX 1602
#define AM_STEP 9

U8G2_SSD1309_128X64_NONAME2_F_4W_SW_SPI u8g2(U8G2_R0, PIN_OLED_SCK, PIN_OLED_MOSI,
                                              PIN_OLED_CS, PIN_OLED_DC, PIN_OLED_RST);
Preferences prefs;

// ======================= VFD =======================
#define NCHIPS 5
#define NBITS  (NCHIPS * 8)

static const char* const LABELS[NBITS] = {
  "S7", "S6", "S5", "S4", "S3", "S2", "S1", "AM",        // U5
  "N1", "2a", "2g", "2f", "2e", "2d", "2c", "2b",        // U6
  "3a", "3g", "3f", "3e", "3d", "3c", "3b", "4a",        // U7
  "4g", "4f", "4e", "4d", "4c", "4b", "5a", "5g",        // U8
  "5f", "5e", "5d", "5c", nullptr, "5b", "dp", "FM"      // U9
};
// szabvanyos 7-szegmens (a..g) -> a VFD betui
static const char* const STD2USER = "edcbafg";
static const char* const DIGITS_STD[10] = {"abcdef", "bc", "abdeg", "abcdg", "bcfg",
                                           "acdfg", "acdefg", "abc", "abcdefg", "abcdfg"};

static uint64_t vfdLast = ~0ULL;

static uint64_t bitOfLabel(const char* l) {
  for (int i = 0; i < NBITS; i++)
    if (LABELS[i] && strcmp(LABELS[i], l) == 0) return 1ULL << i;
  return 0;
}

static uint64_t digitValueMask(int pos, int val) {      // pos 2..5, val -1 = ures
  uint64_t m = 0;
  if (val < 0 || val > 9) return 0;
  char buf[3] = {(char)('0' + pos), 'a', 0};
  for (const char* p = DIGITS_STD[val]; *p; p++) {
    buf[1] = STD2USER[*p - 'a'];
    m |= bitOfLabel(buf);
  }
  return m;
}

static void shiftBit(bool bit) {
  if (!SEGMENT_ACTIVE_HIGH) bit = !bit;
  digitalWrite(PIN_DATA, bit ? LOW : HIGH);          // a ULN invertal
  delayMicroseconds(BIT_US);
  digitalWrite(PIN_CLK, LOW);
  delayMicroseconds(BIT_US);
  digitalWrite(PIN_CLK, HIGH);
  delayMicroseconds(BIT_US);
}

static void vfdWrite(uint64_t f) {
#if SEND_U9_FIRST
  for (int i = NBITS - 1; i >= 0; i--) shiftBit((f >> i) & 1);
#else
  for (int i = 0; i < NBITS; i++) shiftBit((f >> i) & 1);
#endif
  digitalWrite(PIN_STB, LOW);
  delayMicroseconds(BIT_US);
  digitalWrite(PIN_STB, HIGH);
  vfdLast = f;
}

// ======================= Allapot =======================
enum Band { BAND_FM = 0, BAND_AM = 1 };
static Band band = BAND_FM;
static int32_t fmFreq = 9480;
static int32_t amFreq = 1116;
static int sigLevel = 0;            // 0..8
static bool stereo = false, tuned = false;
static bool tefPresent = false;     // valaszol az I2C-n
static bool tefReady = false;       // patch betoltve, a chip vezerelheto
static bool debugPage = false;
static int  volume = 60;            // 0..100 (0 = nema)
static bool muted = false;
static void applyVolume();
static bool prefsDirty = false;
static uint32_t prefsT = 0;

// szimulalt adok (csak ha nincs mukodo TEF)
static const int32_t FM_ST[] = {8810, 9070, 9480, 9860, 10130, 10590};
static const int32_t AM_ST[] = {558, 639, 873, 1116, 1350};

static volatile int32_t  encPos = 0;
static volatile uint32_t encErr = 0;
static volatile uint32_t irEdges = 0;
static volatile uint8_t  encPrev = 0;
static const int8_t ENC_TAB[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};

void IRAM_ATTR encIsr() {
  uint8_t s = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
  int8_t d = ENC_TAB[(encPrev << 2) | s];
  if (d == 0 && s != encPrev) encErr++;
  else encPos += d;
  encPrev = s;
}
// IR: az elvaltasok idobelyegei (a VS1838 kimenete aktiv-alacsony)
#define IR_BUF 100
static volatile uint32_t irT[IR_BUF];
static volatile uint8_t  irN = 0;
static volatile uint32_t irLastEdge = 0;
void IRAM_ATTR irIsr() {
  uint32_t t = micros();
  irEdges++;
  if (irN < IR_BUF) irT[irN++] = t;
  irLastEdge = t;
}

static char     irProto[10] = "";
static uint16_t irAddr = 0;
static uint8_t  irCmd = 0;
static uint32_t irRaw = 0;
static uint32_t irCount = 0, irRepeats = 0, irUnknown = 0, irShowT = 0;

static int32_t curFreq() { return band == BAND_FM ? fmFreq : amFreq; }

static void markDirty() { prefsDirty = true; prefsT = millis(); }

static void tuneBy(int steps) {
  int32_t lo, hi, st, cur;
  if (band == BAND_FM) { lo = FM_MIN; hi = FM_MAX; st = FM_STEP; cur = fmFreq; }
  else                 { lo = AM_MIN; hi = AM_MAX; st = AM_STEP; cur = amFreq; }
  int32_t n = (hi - lo) / st + 1;
  int32_t idx = (cur - lo) / st;
  idx = ((idx + steps) % n + n) % n;
  cur = lo + idx * st;
  if (band == BAND_FM) fmFreq = cur; else amFreq = cur;
  markDirty();
}

static void volBy(int d) {
  volume += d;
  if (volume < 0) volume = 0;
  if (volume > 100) volume = 100;
  if (volume > 0 && d > 0) muted = false;                    // hangero noveles feloldja a nemitast
  applyVolume();
  markDirty();
}

static void toggleMute() { muted = !muted; applyVolume(); markDirty(); }

static void toggleBand() { band = (band == BAND_FM) ? BAND_AM : BAND_FM; markDirty(); }

// ======================= IR tavvezerlo =======================
// A gombok kodjait az OLED-rol (nyomj egy gombot: pl. "IR NEC 00:45") vagy a soros monitorrol
// olvasd le, es ird be az alabbi tablazatba, pl.: {0x0000, 0x45, IR_BAND},
enum IrAction { IR_NONE, IR_UP, IR_DOWN, IR_UP10, IR_DOWN10, IR_BAND, IR_DEBUG, IR_VOLUP, IR_VOLDN, IR_MUTE };
struct IrMap { uint16_t addr; uint8_t cmd; IrAction act; };
static const IrMap IR_MAP[] = {
  {0x00B2, 0xCA, IR_UP10},    // Fel nyil     : +10 lepes (FM: +1 MHz)
  {0x00B2, 0xD2, IR_DOWN10},  // Le nyil      : -10 lepes
  {0x00B2, 0xC1, IR_UP},      // Jobbra nyil  : +1 lepes
  {0x00B2, 0x99, IR_DOWN},    // Balra nyil   : -1 lepes
  {0x00B2, 0xCE, IR_BAND},    // OK           : FM/AM valtas
  {0x00B2, 0x82, IR_BAND},    // Home         : FM/AM valtas
  {0x00B2, 0xC5, IR_DEBUG},   // Menu         : hibakereso oldal
  {0x00B2, 0x80, IR_VOLUP},   // +            : hangero fel
  {0x00B2, 0x81, IR_VOLDN},   // -            : hangero le
  {0x00B2, 0x88, IR_MUTE},    // Mute         : nemitas
  // Meg nincs hasznalva: PWR=0xDC, CANCEL=0x9A
};

static void handleIrCode(uint16_t addr, uint8_t cmd, bool repeat) {
  for (const IrMap& m : IR_MAP) {
    if (m.act == IR_NONE || m.addr != addr || m.cmd != cmd) continue;
    if (m.act == IR_UP) tuneBy(+1);
    else if (m.act == IR_DOWN) tuneBy(-1);
    else if (m.act == IR_UP10) tuneBy(+10);
    else if (m.act == IR_DOWN10) tuneBy(-10);
    else if (m.act == IR_BAND && !repeat) toggleBand();
    else if (m.act == IR_DEBUG && !repeat) { debugPage = !debugPage; markDirty(); }
    else if (m.act == IR_VOLUP) volBy(+2);
    else if (m.act == IR_VOLDN) volBy(-2);
    else if (m.act == IR_MUTE && !repeat) toggleMute();
  }
}

static void decodeIr(const uint32_t* t, int n) {
  if (n < 4) return;                                   // zaj
  uint32_t d0 = t[1] - t[0], d1 = t[2] - t[1];
  const char* proto = nullptr;
  bool repeat = false;
  if (d0 > 7500 && d0 < 10500 && d1 > 3500 && d1 < 5500) proto = "NEC";
  else if (d0 > 7500 && d0 < 10500 && d1 > 1500 && d1 < 3000) { proto = "NEC"; repeat = true; }
  else if (d0 > 3500 && d0 < 5500 && d1 > 3500 && d1 < 5500) proto = "SAMSUNG";

  if (proto && repeat) {
    irRepeats++;
    irShowT = millis();
    handleIrCode(irAddr, irCmd, true);
    return;
  }
  bool ok = proto && n >= 67;
  uint32_t raw = 0;
  if (ok) {
    for (int k = 0; k < 32; k++) {
      uint32_t space = t[4 + 2 * k] - t[3 + 2 * k];
      if (space > 1100 && space < 2300) raw |= 1UL << k;
      else if (space < 300 || space >= 1100) { ok = false; break; }
    }
  }
  if (!ok) {
    irUnknown++;
    Serial.printf("IR ismeretlen: %d elvaltas, idok (us):", n);
    for (int i = 0; i + 1 < n && i < 10; i++) Serial.printf(" %lu", (unsigned long)(t[i + 1] - t[i]));
    Serial.println();
    return;
  }
  uint8_t a = raw & 0xFF, na = (raw >> 8) & 0xFF, c = (raw >> 16) & 0xFF, nc = (raw >> 24) & 0xFF;
  bool addrOk = (uint8_t)(a ^ na) == 0xFF;
  bool cmdOk = (uint8_t)(c ^ nc) == 0xFF;
  irAddr = addrOk ? a : (uint16_t)(raw & 0xFFFF);
  irCmd = c;
  irRaw = raw;
  snprintf(irProto, sizeof irProto, "%s", proto);
  irCount++;
  irShowT = millis();
  Serial.printf("IR %s addr=0x%04X cmd=0x%02X raw=0x%08lX%s\n", irProto, irAddr, irCmd,
                (unsigned long)raw, cmdOk ? "" : " (cmd ellenorzo hibas)");
  handleIrCode(irAddr, irCmd, false);
}

static void irPoll() {
  uint32_t t[IR_BUF];
  int n = 0;
  bool done = false;
  noInterrupts();
  n = irN;
  done = n > 0 && (uint32_t)(micros() - irLastEdge) > 12000;
  if (done) {
    for (int i = 0; i < n; i++) t[i] = irT[i];
    irN = 0;
  }
  interrupts();
  if (done) decodeIr(t, n);
}

// ======================= Bemenetek =======================
static void handleEncoder(uint32_t now) {
  static int32_t lastPos = 0;
  static uint32_t lastStepT = 0;
  int32_t p = encPos;
  int32_t d = (p - lastPos) / 4;           // 4 atmenet = 1 kattanas
  if (d != 0) {
    lastPos += d * 4;
    uint32_t dt = now - lastStepT;
    lastStepT = now;
    int mult = (dt < 60) ? 10 : (dt < 150 ? 3 : 1);
    tuneBy(d * mult);
  }
}

// a fel/le gomb az A, illetve B vonalat huzza le (nem forgatas): tartott allapot = gomb
static void pollUpDown(uint32_t now) {
  static int lastDir = 0;
  static uint32_t since = 0, lastRep = 0;
  uint8_t a = digitalRead(PIN_ENC_A), b = digitalRead(PIN_ENC_B);
  int dir = (!a && b) ? +1 : ((a && !b) ? -1 : 0);
  if (dir != lastDir) { lastDir = dir; since = now; lastRep = 0; return; }
  if (!dir) return;
  if (lastRep == 0) {
    if (now - since > 150) { volBy(2 * dir); lastRep = now; }
  } else if (now - since > 500 && now - lastRep > 120) {
    volBy(2 * dir); lastRep = now;
  }
}

static void pollButtons(uint32_t now) {
  static bool swDown = false, btDown = false;
  static uint32_t swChange = 0, swPress = 0, btChange = 0;
  bool sw = digitalRead(PIN_ENC_SW) == LOW;
  bool bt = digitalRead(PIN_BTN) == LOW;
  if (sw != swDown && now - swChange > 30) {
    swDown = sw;
    swChange = now;
    if (sw) swPress = now;
    else if (now - swPress >= 700) debugPage = !debugPage;   // hosszu nyomas
    else toggleBand();                                       // rovid nyomas
  }
  if (bt != btDown && now - btChange > 30) {
    btDown = bt;
    btChange = now;
    if (!bt) toggleBand();
  }
}

// ======================= Szimulacio es TEF =======================
static void updateSignal(uint32_t now) {
  if (tefReady) return;                       // a valodi chip adja az ertekeket
  static uint32_t t = 0;
  if (now - t < 250) return;
  t = now;
  const int32_t* st = (band == BAND_FM) ? FM_ST : AM_ST;
  int n = (band == BAND_FM) ? 6 : 5;
  int32_t f = curFreq(), dmin = 1 << 30;
  for (int i = 0; i < n; i++) { int32_t d = abs(f - st[i]); if (d < dmin) dmin = d; }
  int unit = (band == BAND_FM) ? 5 : 3;
  int lvl = 8 - (int)(dmin / unit);
  if (lvl < 0) lvl = 0;
  if (lvl > 0 && (now / 300) % 7 == 0) lvl--;     // kis ingadozas
  sigLevel = lvl;
  tuned = lvl >= 6;
  stereo = (band == BAND_FM) && lvl >= 5;
}

static bool probe(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}


// ======================= TEF6686 vezerles =======================
// I2C protokoll: [modul, parancs, 1, adat(16 bit, big endian)...]; olvasas: iras [modul,parancs,1], majd 2*n byte
// modul: 32 = FM, 33 = AM, 48 = AUDIO, 64 = APPL
static int      tefState = -1;               // APPL operation status (diagnosztika)
static int      tefLevelDb = 0;              // dBuV
static int      tefUsn = 0;                  // 0..1000 (0,1 %)
static uint32_t tefInitTry = 0, tefTuneT = 0, tefPollT = 0, tefRdsT = 0;
static uint8_t  tefFail = 0;
static int      tefBandSet = -1;
static int32_t  tefFmSet = -1, tefAmSet = -1;
static uint16_t rdsPI = 0;
static bool     rdsPiValid = false;
static char     rdsPS[9] = "        ", psBuf[9] = "        ";
static uint8_t  psMask = 0;
static bool     psValid = false;
static uint32_t rdsGroups = 0, rdsVer = 0;

static bool tefCmd(uint8_t mdl, uint8_t cmd, uint8_t n, uint16_t a, uint16_t b, uint16_t c, uint16_t d) {
  uint16_t arg[4] = {a, b, c, d};
  Wire.beginTransmission(TEF_ADDR);
  Wire.write(mdl); Wire.write(cmd); Wire.write((uint8_t)1);
  for (uint8_t i = 0; i < n && i < 4; i++) { Wire.write((uint8_t)(arg[i] >> 8)); Wire.write((uint8_t)arg[i]); }
  return Wire.endTransmission() == 0;
}

static bool tefCmd(uint8_t m, uint8_t c, uint8_t n, uint16_t a) { return tefCmd(m, c, n, a, 0, 0, 0); }
static bool tefCmd(uint8_t m, uint8_t c, uint8_t n, uint16_t a, uint16_t b) { return tefCmd(m, c, n, a, b, 0, 0); }
static bool tefCmd(uint8_t m, uint8_t c, uint8_t n, uint16_t a, uint16_t b, uint16_t c3) { return tefCmd(m, c, n, a, b, c3, 0); }

static bool tefGet(uint8_t mdl, uint8_t cmd, uint16_t* r, uint8_t n) {
  Wire.beginTransmission(TEF_ADDR);
  Wire.write(mdl); Wire.write(cmd); Wire.write((uint8_t)1);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom((uint8_t)TEF_ADDR, (uint8_t)(2 * n)) != 2 * n) return false;
  for (uint8_t i = 0; i < n; i++) {
    uint16_t hi = Wire.read();
    r[i] = (hi << 8) | Wire.read();
  }
  return true;
}

// A patch-tabla: [hossz, bajtok...] rekordok, a 0 hossz a vege; {2, 0xFF, ms} = varakozas
static bool tefLoadPatch() {
  const uint8_t* p = DSP_INIT;
  int errors = 0;
  for (;;) {
    uint8_t len = pgm_read_byte_near(p++);
    if (!len) break;
    if (len == 2 && pgm_read_byte_near(p) == 0xFF) {
      delay(pgm_read_byte_near(p + 1));
      p += 2;
    } else {
      Wire.beginTransmission(TEF_ADDR);
      for (uint8_t i = 0; i < len; i++) Wire.write(pgm_read_byte_near(p++));
      if (Wire.endTransmission() != 0) errors++;
    }
  }
  return errors == 0;
}

static void rdsClear() {
  rdsPiValid = false; psValid = false; psMask = 0;
  memset(rdsPS, ' ', 8); memset(psBuf, ' ', 8);
  rdsGroups = 0; rdsVer++;
}

static void tefShowMsg(const char* m) {
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(0, 30, m);
  u8g2.sendBuffer();
}

static void tefTune() {
  if (band == BAND_FM) {
    tefCmd(32, 1, 2, 1, (uint16_t)fmFreq);               // preset, 10 kHz egyseg
    tefCmd(32, 81, 3, 1, 1, 0);                          // RDS dekoder be, ujrainditas
    tefFmSet = fmFreq;
  } else {
    tefCmd(33, 1, 2, 1, (uint16_t)amFreq);               // kHz
    tefAmSet = amFreq;
  }
  rdsClear();
  tefTuneT = millis();
}

static void tefApplyBand() {
  if (band == BAND_FM) tefCmd(32, 10, 4, 1, 2360, 1000, 1000);   // sav: automatikus (236 kHz)
  else                 tefCmd(33, 10, 2, 0, 40);                 // AM: 4 kHz
  tefBandSet = band;
  tefTune();
}

// hangero: 0..100 -> -59,9 .. 0 dB (0,1 dB egysegben), 0 vagy nemitas = nema
static void applyVolume() {
  if (!tefReady) return;
  int db10 = -599 + (volume * 599 + 50) / 100;
  tefCmd(48, 11, 1, (muted || volume == 0) ? 1 : 0);
  tefCmd(48, 10, 1, (uint16_t)(int16_t)db10);
}

static bool tefInit() {
  tefReady = false;
  tefInitTry = millis();
  uint16_t st = 0;
  if (!tefGet(64, 128, &st, 1)) { tefState = -1; return false; }
  tefState = st;
  if (st < 2) {
    tefShowMsg("TEF6686 patch...");
    if (!tefLoadPatch()) { Serial.println("TEF: patch iras hiba (I2C)"); return false; }
  } else if (st > 2) {
    tefCmd(64, 1, 1, 1);
  }
  delay(50);
  if (tefGet(64, 128, &st, 1)) tefState = st;
  tefCmd(32, 31, 1, 500);                                // FM de-emphasis 50 us
  tefBandSet = -1; tefFmSet = tefAmSet = -1; tefFail = 0;
  tefReady = true;
  applyVolume();
  tefApplyBand();
  Serial.printf("TEF6686 kesz (allapot %d)\n", tefState);
  return true;
}

static void tefSync() {
  if (!tefReady) return;
  if ((int)band != tefBandSet) tefApplyBand();
  else if (band == BAND_FM && fmFreq != tefFmSet) tefTune();
  else if (band == BAND_AM && amFreq != tefAmSet) tefTune();
}

static char rdsChar(uint8_t c) { return (c >= 0x20 && c < 0x7F) ? (char)c : ' '; }

static void rdsHandle(const uint16_t* d) {
  uint8_t eA = (d[5] >> 14) & 3, eB = (d[5] >> 12) & 3, eD = (d[5] >> 8) & 3;
  rdsGroups++;
  if (eA == 0 && (!rdsPiValid || rdsPI != d[1])) { rdsPI = d[1]; rdsPiValid = true; rdsVer++; }
  if (eB != 0) return;
  if ((d[2] >> 12) == 0 && eD == 0) {                    // 0A / 0B csoport: PS nev 2 karaktere
    uint8_t seg = d[2] & 3;
    psBuf[seg * 2] = rdsChar(d[4] >> 8);
    psBuf[seg * 2 + 1] = rdsChar(d[4] & 0xFF);
    psMask |= 1 << seg;
    if (psMask == 0xF) {
      if (!psValid || memcmp(rdsPS, psBuf, 8) != 0) { memcpy(rdsPS, psBuf, 8); psValid = true; rdsVer++; }
      psMask = 0;
    }
  }
}

static void tefPoll(uint32_t now) {
  if (!tefReady) return;
  uint16_t q[6] = {0};
  if (now - tefRdsT >= 50) {
    tefRdsT = now;
    if (band == BAND_FM) {
      uint16_t d[6] = {0};
      if (tefGet(32, 131, d, 6) && (d[0] & 0x8000)) rdsHandle(d);
    }
  }
  if (now - tefPollT < 100 || now - tefTuneT < 60) return;
  tefPollT = now;
  bool ok;
  if (band == BAND_FM) {
    uint16_t ss = 0;
    ok = tefGet(32, 128, q, 6) && tefGet(32, 133, &ss, 1);
    if (ok) { stereo = (ss & 0x8000) != 0; tefUsn = q[2]; }
  } else {
    ok = tefGet(33, 128, q, 4);
    if (ok) { stereo = false; tefUsn = 0; }
  }
  if (!ok) {
    if (++tefFail >= 20) { tefReady = false; Serial.println("TEF: nem valaszol"); }
    return;
  }
  tefFail = 0;
  tefLevelDb = (int)((int16_t)q[1]) / 10;
  int lv = (tefLevelDb - 6) / 7;                        // 0..8
  sigLevel = lv < 0 ? 0 : (lv > 8 ? 8 : lv);
  tuned = (band == BAND_FM) ? (tefLevelDb >= 18 && tefUsn <= 300) : (tefLevelDb >= 20);
}

static void tefReport() {
  Serial.printf("TEF: present=%d ready=%d state=%d %s %ld level=%d dBuV usn=%d.%d%% stereo=%d tuned=%d\n",
                tefPresent, tefReady, tefState, band == BAND_FM ? "FM(10kHz)" : "AM(kHz)", (long)curFreq(),
                tefLevelDb, tefUsn / 10, tefUsn % 10, stereo, tuned);
  Serial.printf("RDS: csoport=%lu PI=%s%04X PS=[%s]%s\n", (unsigned long)rdsGroups, rdsPiValid ? "" : "?", rdsPI,
                rdsPS, psValid ? "" : " (nem teljes)");
}

static void probeTef(uint32_t now) {
  static uint32_t t = 0;
  if (now - t < 2000) return;
  t = now;
  bool p = probe(TEF_ADDR);
  if (p != tefPresent) {
    tefPresent = p;
    Serial.println(p ? "TEF6686 megtalalva (0x64)" : "TEF6686 nincs");
    if (!p) tefReady = false;
  }
  if (p && !tefReady && now - tefInitTry > 10000) tefInit();   // (ujra)probalkozas
}

static void i2cScan() {
  Serial.println("I2C keresés:");
  int found = 0;
  for (uint8_t a = 1; a < 127; a++)
    if (probe(a)) { Serial.printf("  0x%02X\n", a); found++; }
  if (!found) Serial.println("  nincs eszkoz");
}

// ======================= VFD kijelzes =======================
static uint64_t vfdFrame() {
  uint64_t m = 0;
  int lv7 = (sigLevel * 7 + 4) / 8;
  // a jelerosseg-kockak S7-tol S1 fele noveszkednek (a VFD-n fordított sorrend)
  for (int i = 1; i <= lv7; i++) { char b[3] = {'S', (char)('0' + (8 - i)), 0}; m |= bitOfLabel(b); }
  m |= bitOfLabel(band == BAND_FM ? "FM" : "AM");
  if (band == BAND_FM) {
    int mhz = fmFreq / 100, tenth = (fmFreq / 10) % 10, hund = fmFreq % 10;
    if (mhz >= 100) m |= bitOfLabel("N1");
    m |= digitValueMask(2, (mhz / 10) % 10) | digitValueMask(3, mhz % 10);
    m |= bitOfLabel("dp");
    m |= digitValueMask(4, tenth) | digitValueMask(5, hund);
  } else {
    if (amFreq >= 1000) m |= bitOfLabel("N1");
    m |= digitValueMask(3, (amFreq / 100) % 10) | digitValueMask(4, (amFreq / 10) % 10) |
         digitValueMask(5, amFreq % 10);
  }
  return m;
}

// ======================= OLED =======================
static int fmX(int32_t u) { return 20 + (int)((u - 8750) * 98L / 2050); }
static int amX(int32_t f) { return 20 + (int)((f - 531) * 98L / 1071); }

static void centerText(int cx, int y, const char* s) {
  int w = u8g2.getStrWidth(s);
  int x = cx - w / 2;
  if (x < 14) x = 14;
  if (x + w > 127) x = 127 - w;
  u8g2.drawStr(x, y, s);
}

static void drawScales() {
  u8g2.setFont(u8g2_font_4x6_tr);
  // jelzo (FM / AM) - az aktiv sav inverz
  if (band == BAND_FM) { u8g2.drawBox(0, 9, 12, 8); u8g2.setDrawColor(0); }
  u8g2.drawStr(2, 15, "FM");
  u8g2.setDrawColor(1);
  if (band == BAND_AM) { u8g2.drawBox(0, 16, 12, 8); u8g2.setDrawColor(0); }
  u8g2.drawStr(2, 22, "AM");
  u8g2.setDrawColor(1);

  // FM skala
  u8g2.drawBox(15, 13, 110, 2);
  for (int mhz = 90; mhz <= 106; mhz += 2) {
    if (mhz == 92 || mhz == 98 || mhz == 104) continue;
    u8g2.drawVLine(fmX(mhz * 100), 11, 2);
  }
  const int32_t fmMajor[5] = {8750, 9200, 9800, 10400, 10800};
  const char* fmLab[5] = {"87.5", "92", "98", "104", "108"};
  for (int i = 0; i < 5; i++) {
    int x = fmX(fmMajor[i]);
    u8g2.drawVLine(x, 10, 3);
    centerText(x, 9, fmLab[i]);
  }
  // AM skala
  u8g2.drawBox(15, 18, 110, 2);
  for (int k = 600; k <= 1500; k += 100) {
    if (k == 800 || k == 1100 || k == 1400) continue;
    u8g2.drawVLine(amX(k), 20, 2);
  }
  const int32_t amMajor[5] = {531, 800, 1100, 1400, 1602};
  const char* amLab[5] = {"531", "800", "1100", "1400", "1602"};
  for (int i = 0; i < 5; i++) {
    int x = amX(amMajor[i]);
    u8g2.drawVLine(x, 20, 3);
    centerText(x, 28, amLab[i]);
  }
  // mutatok: az aktiv savnal teli, a masiknal ures
  int xf = fmX(fmFreq), xa = amX(amFreq);
  if (band == BAND_FM) u8g2.drawTriangle(xf - 3, 8, xf + 3, 8, xf, 12);
  else u8g2.drawLine(xf - 2, 9, xf + 2, 9);
  if (band == BAND_AM) u8g2.drawTriangle(xa, 21, xa - 3, 25, xa + 3, 25);
  else u8g2.drawLine(xa - 2, 24, xa + 2, 24);
}

static void drawMain() {
  u8g2.clearBuffer();
  drawScales();
  u8g2.drawHLine(4, 32, 120);

  // nagy frekvencia
  char buf[16];
  if (band == BAND_FM) snprintf(buf, sizeof buf, "%d.%d", fmFreq / 100, (fmFreq / 10) % 10);
  else snprintf(buf, sizeof buf, "%d", (int)amFreq);
  u8g2.setFont(u8g2_font_logisoso20_tf);
  u8g2.drawStr(3, 55, buf);
  int w = u8g2.getStrWidth(buf);
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(3 + w + 3, 55, band == BAND_FM ? "MHz" : "kHz");

  // jobb oszlop
  u8g2.setFont(u8g2_font_4x6_tr);
  const char* mode = (band == BAND_FM) ? (stereo ? "FM [STEREO]" : "FM [MONO]") : "AM [MONO]";
  char irTxt[20];
  if (irCount > 0 && millis() - irShowT < 2000) {            // az utolso IR kod 2 mp-ig
    snprintf(irTxt, sizeof irTxt, "IR %02X:%02X", (unsigned)(irAddr & 0xFF), (unsigned)irCmd);
    mode = irTxt;
  }
  u8g2.drawStr(124 - u8g2.getStrWidth(mode), 41, mode);
  char volTxt[12];
  if (muted || volume == 0) snprintf(volTxt, sizeof volTxt, "MUTE");
  else snprintf(volTxt, sizeof volTxt, "VOL %d", volume);
  u8g2.drawStr(124 - u8g2.getStrWidth(volTxt), 48, volTxt);
  u8g2.drawStr(82, 55, "SIG:");
  for (int i = 0; i < 8; i++) {
    int x = 100 + 3 * i;
    if (i < sigLevel) u8g2.drawBox(x, 51, 2, 4);
    else { u8g2.drawHLine(x, 51, 2); u8g2.drawHLine(x, 54, 2); }
  }
  // RDS-sor
  u8g2.drawStr(2, 63, "RDS:");
  u8g2.drawStr(19, 63, "[");
  char rdsTxt[10];
  if (!tefPresent) snprintf(rdsTxt, sizeof rdsTxt, "TEF NINCS");
  else if (!tefReady) snprintf(rdsTxt, sizeof rdsTxt, "TEF HIBA");
  else if (band == BAND_AM) snprintf(rdsTxt, sizeof rdsTxt, "--");
  else if (psValid) snprintf(rdsTxt, sizeof rdsTxt, "%s", rdsPS);
  else snprintf(rdsTxt, sizeof rdsTxt, "--------");
  u8g2.drawStr(49 - u8g2.getStrWidth(rdsTxt) / 2, 63, rdsTxt);
  u8g2.drawStr(75, 63, "]");
  if (stereo) u8g2.drawStr(91, 63, "ST");
  if (tuned) u8g2.drawStr(104, 63, "TUNED");
  u8g2.sendBuffer();
}

static void drawDebug() {
  char l[32];
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_tr);
  snprintf(l, sizeof l, "A%d B%d SW%d BT%d IR%d", digitalRead(PIN_ENC_A), digitalRead(PIN_ENC_B),
           digitalRead(PIN_ENC_SW), digitalRead(PIN_BTN), digitalRead(PIN_IR));
  u8g2.drawStr(0, 10, l);
  snprintf(l, sizeof l, "ENC %ld /4:%ld E:%lu", (long)encPos, (long)(encPos / 4), (unsigned long)encErr);
  u8g2.drawStr(0, 21, l);
  if (irCount > 0) snprintf(l, sizeof l, "IR %s %04X:%02X #%lu", irProto, (unsigned)irAddr, (unsigned)irCmd, (unsigned long)irCount);
  else snprintf(l, sizeof l, "IR: nincs kod");
  u8g2.drawStr(0, 32, l);
  snprintf(l, sizeof l, "r%lu ?%lu e%lu TEF%s%d", (unsigned long)irRepeats, (unsigned long)irUnknown,
           (unsigned long)irEdges, tefReady ? ":" : "!", tefState);
  u8g2.drawStr(0, 43, l);
  if (tefReady) snprintf(l, sizeof l, "%s %ld %ddB P%04X", band == BAND_FM ? "FM" : "AM", (long)curFreq(), tefLevelDb, rdsPI);
  else snprintf(l, sizeof l, "%s %ld sig:%d", band == BAND_FM ? "FM" : "AM", (long)curFreq(), sigLevel);
  u8g2.drawStr(0, 54, l);
  u8g2.sendBuffer();
}

// ======================= Arduino =======================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_DATA, OUTPUT); digitalWrite(PIN_DATA, HIGH);
  pinMode(PIN_CLK,  OUTPUT); digitalWrite(PIN_CLK,  HIGH);
  pinMode(PIN_STB,  OUTPUT); digitalWrite(PIN_STB,  HIGH);
  pinMode(PIN_OE,   OUTPUT); digitalWrite(PIN_OE,   HIGH);   // tiltva
  vfdWrite(0);
  digitalWrite(PIN_OE, LOW);                                  // engedelyezve (teljes fenyero)

  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_ENC_SW, INPUT);
  pinMode(PIN_ENC_A, INPUT);
  pinMode(PIN_ENC_B, INPUT);
  pinMode(PIN_IR, INPUT);
  encPrev = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_IR), irIsr, CHANGE);

  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(100000);

  prefs.begin("radio", false);
  band = prefs.getUChar("band", 0) == 1 ? BAND_AM : BAND_FM;
  fmFreq = prefs.getInt("fm", 9480);
  amFreq = prefs.getInt("am", 1116);
  volume = prefs.getUChar("vol", 60);
  if (volume > 100) volume = 60;
  muted = prefs.getUChar("mute", 0) == 1;
  if (fmFreq < FM_MIN || fmFreq > FM_MAX || (fmFreq - FM_MIN) % FM_STEP) fmFreq = 9480;
  if (amFreq < AM_MIN || amFreq > AM_MAX || (amFreq - AM_MIN) % AM_STEP) amFreq = 1116;

  u8g2.begin();
  u8g2.setFontMode(1);

  // indulaskor minden szegmens 0,7 s-ig
  uint64_t all = 0;
  for (int i = 0; i < NBITS; i++) if (LABELS[i]) all |= 1ULL << i;
  vfdWrite(all);
  delay(700);
  tefPresent = probe(TEF_ADDR);
  Serial.println(tefPresent ? "TEF6686 megtalalva (0x64)" : "TEF6686 nincs");
  if (tefPresent) tefInit();
  Serial.println("Radio felulet kesz. Parancsok: i d m t r");
}

void loop() {
  uint32_t now = millis();
  handleEncoder(now);
  pollUpDown(now);
  pollButtons(now);
  tefSync();
  tefPoll(now);
  updateSignal(now);
  probeTef(now);
  irPoll();

  while (Serial.available()) {
    char c = Serial.read();
    if (c == 'i') i2cScan();
    else if (c == 'd') debugPage = !debugPage;
    else if (c == 'm') toggleBand();
    else if (c == 't') tefReport();
    else if (c == 'r') { if (probe(TEF_ADDR)) tefInit(); else Serial.println("TEF nincs"); }
  }

  uint64_t f = vfdFrame();
  if (f != vfdLast) vfdWrite(f);

  static uint32_t drawT = 0;
  static int32_t lastFm = -1, lastAm = -1;
  static int lastSig = -1, lastFlags = -1;
  bool irShow = irCount > 0 && now - irShowT < 2000;
  static uint32_t lastIrCount = 0, lastIrRep = 0, lastRdsVer = 0, lastVol = 0;
  int flags = (band == BAND_AM) | (stereo << 1) | (tuned << 2) | (tefPresent << 3) | (debugPage << 4) | (irShow << 5) | (tefReady << 6) | (muted << 7);
  bool changed = fmFreq != lastFm || amFreq != lastAm || sigLevel != lastSig || flags != lastFlags ||
                 irCount != lastIrCount || irRepeats != lastIrRep || rdsVer != lastRdsVer || volume != (int)lastVol;
  lastIrCount = irCount; lastIrRep = irRepeats; lastRdsVer = rdsVer; lastVol = volume;
  if (changed || (debugPage && now - drawT > 100) || now - drawT > 1000) {
    drawT = now;
    lastFm = fmFreq; lastAm = amFreq; lastSig = sigLevel; lastFlags = flags;
    if (debugPage) drawDebug(); else drawMain();
  }

  if (prefsDirty && now - prefsT > 3000) {
    prefsDirty = false;
    prefs.putUChar("band", band == BAND_AM ? 1 : 0);
    prefs.putInt("fm", fmFreq);
    prefs.putInt("am", amFreq);
    prefs.putUChar("vol", volume);
    prefs.putUChar("mute", muted ? 1 : 0);
  }
}
