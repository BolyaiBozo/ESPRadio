# ESPRadio

ESP32-es FM/AM rádió TEF6686 tunerrel, VFD kijelzővel, OLED kijelzővel. Tanulói pilot projekt.

## In English: 

ESPRadio is an ESP32-based FM/AM radio built around a TEF6686 tuner, with RDS station names, an OLED display, and a vintage VFD display, controlled by a rotary encoder, buttons and an IR remote. It started as a demo for a talk on radio history, from the spark-gap telegraph to RDS, and doubles as a school project for students to build and extend. It is not a finished product: software and electronics students can add features or design a PCB, and internet radio over WiFi is planned for V2.0.

![Rádió protó](images/tuner.jpeg)

## Miért készült

A projekt egy rádiótechnikai előadásként indult, amely a szikratávírótól az RDS-ig mutatja be a rádiózás történetét. Az előadást egy RDS-tuneres bemutató zárja.

Két másik cél is kialakult közben:

* **Szakkör.** Az ESP32-es programozási kurzus résztvevői egy működő, látványos eszközön láthatják, mire jó a tanult anyag,  kedvet kaphatnak a fejlesztéshez.
* **KIT az iskolának.** Legyen olyan készlet, amit az elektrotechnikus tanulók összeépíthetnek, és akik kevésbé programoznak, de szívesen terveznének hozzá pl. nyomtatott áramkört. Ehhez nem készült panel, az enyém egy próbapanelen van összerakva. A szoftver programozó tanulók is láthatnak benne fantáziát és programozhatnak rá új funkciókat.

Az iskolában van egy csomó rádióhoz készült VFD kijelző. Ezek csak számokat és jelszintet tudnak mutatni, az RDS szöveg nem jeleníthető meg rajtuk. Ezért lett a projektbe egy OLED kijelző is.

Az internetrádió a következő lépés: az ESP32 WiFi-je erre alkalmas, a V2.0 ezt fogja tudni. Ebben a verzióban még nincs benne.

## Mit tud

* FM 87,5–108 MHz, 100 kHz-es lépéssel
* AM (középhullám) 531–1602 kHz, 9 kHz-es lépéssel
* RDS állomásnév (PS) kijelzése
* Jelszint, stereo és hangolás jelzés
* Hangerő és némítás
* A VFD a frekvenciát, az AM/FM jelzést és a jelszintet mutatja
* Az OLED a skálát, a frekvenciát, a jelszintet, az RDS nevet és a hangerőt mutatja
* Vezérlés enkóderrel, gombokkal és infravörös távirányítóval
* Az utolsó sáv, frekvencia és hangerő kikapcsolás után is megmarad
* TEF modul nélkül is elindul, szimulált jelszinttel, az OLED jelzi, hogy nincs TEF

## Műszaki adatok

|Vezérlő	<br />|ESP32-WROOM-32U, 38 kivezetéses DEV-BOARD|
|-|-|
|Tuner|TEF6686 modul (I2C, 0x64), 5 V-ról|
|VFD|Futaba FG79C1, 5 db CD4094B soros léptetőregiszter (40 bit), ULN2003 szintillesztő, 12 V|
|OLED|2,42" SSD1309, 128×64, SPI|
|Bemenetek|rotary enkóder, 2 nyomógomb, VS1838 IR vevő, BOOT gomb|
|Táp|12 V, buck konverterrel 5 V, a 3,3 V.|
|Könyvtár|U8g2|
|Fejlesztés|Arduino IDE, ESP32 board csomag|
|Erősítő (analóg)|PAM8406|

Későbbiekben egy I2S-es DAC (PCM5102A) kerülhet felhasználásra a digitális rádiózáshoz.

### Lábkiosztás ESP32-DEV-BOARD

|Funkció|GPIO|
|-|-|
|VFD DATA, CLK, STB, OE|23, 18, 5, 19|
|OLED SCK, MOSI, CS, DC, RST|14, 13, 16, 17, 4|
|TEF SDA, SCL|21, 22|
|Enkóder A, B, gomb|34, 35, 39|
|IR vevő|36|
|BOOT gomb|0|
|Később: I2S BCLK, LRCK, DOUT|26, 25, 27|
|Később: bemenetválasztó, némítás|33, 32|

A VFD-t meghajtó CD4094-ek vezérlő jeleit az ULN2003 illeszti, ami invertál.

## Fájlok

|Mappa|Tartalom|
|-|-|
|docs|A felhasznált alkatrészek adatlapjai.|
|radio/_ui/|A rádió programja. A "tef6686\_patch.h" a TEF gyári firmware-patchje, egy mappában kell lennie a ".ino"-val.|
|tests/hw\_test/|Hardverteszt. Szegmensenként végigmegy a VFD-n, számokat és fényerőt próbál, az OLED-en mutatja az enkóder, a gombok és az IR állapotát. Összeszerelés után ezzel érdemes kezdeni.|
|tests/oled\_test/|OLED diagnosztika. Megmutatja, melyik vezérlőtípus működik a modulodon, és billegteti a lábakat, hogy műszerrel mérhető legyen.|

## Használat

### Feltöltés

1. Arduino IDE-ben az ESP32 board csomagot, és a Könyvtárkezelőből az **U8g2** könyvtárat kell telepíteni.
2. Nyisd meg a `radio\_ui/radio\_ui.ino` fájlt. Board: ESP32 Dev Module.
3. Feltöltés USB-n.

**Figyelem: az USB és az 5 V-os jumper egyszerre ne legyen bent.** Nálam jumper köti össze a panel 5 V-ját a fejlesztőlap 5 V-os lábával, dióda nélkül. USB-s programozáskor a jumpert ki kell venni, és a panel 12 V-ját ki kell kapcsolni, különben a buck konverter és az USB-port egymásba táplál. Egy Schottky diódát (a rajzon a D2 1N5819), a két forrás biztonságosan összekapcsolható.

### Indítás

Bekapcsoláskor 0,7 másodpercig minden VFD szegmens világít. Ha van TEF, az OLED-en megjelenik a `TEF6686 patch...` felirat, a patch betöltése néhány másodperc. Utána a rádió az utoljára hallgatott állomáson indul.

### Kezelés

|Vezérlő|Funkció|
|-|-|
|Enkóder forgatása|hangolás, gyors forgatásnál nagyobb lépéssel|
|Enkóder gomb, rövid|FM/AM váltás|
|Enkóder gomb, hosszú (0,7 s)|hibakereső oldal|
|BOOT gomb|FM/AM váltás|
|Fel / le gomb|hangerő (tartva ismétel)|

Távirányító (a kódok a saját távirányítómhoz tartoznak, lásd lent):

|Gomb|Funkció|
|-|-|
|Fel / le nyíl|hangolás ±10 lépés (FM-en ±1 MHz)|
|Jobbra / balra nyíl|hangolás ±1 lépés|
|OK, Home|FM/AM váltás|
|Menu|hibakereső oldal|
|+ / −|hangerő|
|Mute|némítás|

### Saját távirányító beállítása

A program NEC és Samsung formátumot ismer. Nyomj meg egy gombot: a kód 2 másodpercre megjelenik az OLED-en az FM felirat helyén, és a soros monitoron is (115200 baud), például:

```
IR NEC addr=0x00B2 cmd=0xCA
```

A `radio\_ui.ino` elején lévő `IR\_MAP` táblába kell beírni a saját címedet és a gombok parancsait.

### Soros monitor (115200 baud)

|Karakter|Funkció|
|-|-|
|i|I2C eszközök keresése|
|d|hibakereső oldal|
|m|FM/AM váltás|
|t|TEF állapot kiírása (jelszint, stereo, RDS)|
|r|TEF újraindítása, patch újratöltése|

### Ha valami nem működik

* **"TEF NINCS"** az RDS sorban: a TEF nem válaszol az I2C-n. Nézd meg a bekötést és az 5 V-os tápot, az "i" parancs listájában a 0x64 címnek szerepelnie kell.
* **"TEF HIBA"**: a TEF válaszol, de a patch betöltése nem sikerült. Az "r" parancs újra próbálja, magától is próbálkozik 10 másodpercenként.
* **Nem jelenik meg az RDS név**: valószínűleg gyenge a jel. Az RDS-hez erős, tiszta vétel kell, először az antennát nézd meg. A "t" parancs kiírja, érkezik-e RDS csoport.
* **A lap indulás után folyton újraindul** ("flash read err" a soros monitoron): valamelyik 6–11 láb földre vagy tápra van zárva. Nálam a CMD láb volt földön.
* **A lap újraindul, ha jelet kap az IR vevő**: az EN láb és a GPIO36 között folyasztószer-maradvány vagy szennyeződés volt. 
* **A VFD szegmensei rossz helyen világítanak**: a CD4094 kimeneteinek sorrendje a kijelző bekötésétől függ. Futtasd a "hw\_test"-et, és igazítsd a címtáblázatot a saját kijelzőbekötésedhez - panelhoz.

## Mi jöhet még

Ötletek a továbbfejlesztéshez:

* V2.0: internetrádió WiFi-n
* I2S-es DAC (PCM5102A) és bemenetválasztó, hangerő a digitális oldalon
* RDS RadioText (futó szöveg) kijelzése
* Tárolt állomások, állomáskereső
* Web felület a beállításokhoz
* Nyomtatott áramkör a KIT-hez

## Licenc és köszönet

A projekt GPL-3.0 licenc alatt van, mert a TEF6686 patch (`tef6686\_patch.h`) GPL-es forrásból származik.

* [VoXiTPro / marsel90 (Eustake) TEF6686 sketch](https://github.com/voxit1512/Tef6686), Konrad Kosmatka XDR-GTK munkájára építve: innen van a patch és az I2C parancsok
* [PE5PVB TEF6686\_ESP32](https://github.com/PE5PVB/TEF6686_ESP32): az RDS beállítások forrása
* [U8g2](https://github.com/olikraus/u8g2) az OLED kezeléséhez

