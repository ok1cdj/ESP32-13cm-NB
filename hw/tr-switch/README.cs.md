# TR-SWITCH 13 cm — T/R přepínač s HMC8038

[English](README.md) · česky

> **Stav: v1 změřená malým signálem (VNA), výkonové zkoušky čekají.** v1 objednaná u JLCPCB 21. 10. 2026,
> změřená 22. 11. 2026, výsledky níže. Data tady jsou **v2** (opravené zemní pady SMA, viz níže), ta se zatím nevyráběla.
> Plán měření a výsledky: report, [kap. 4](docs/report.md#4-plán-měření-osazené-desky), grafy v [`docs/mereni-v1.pdf`](docs/mereni-v1.pdf).

Testovací deska přepínače vysílání/příjem pro pásmo 13 cm (2320–2345 MHz):
- **HMC8038** (SPDT, 0,1–6 GHz), porty **ANT / TX / RX** na SMA edge-mount;
- pojistka **AND (74AHCT1G08)**: PA smí klíčovat jen tehdy, když je spínač v TX;
- klíčování PA v obou polaritách (PA_EN „+“, PA_KEY_N „GND“), zpětné čtení PA_EN_RB do C3;
- LED TX/RX ukazují skutečný stav spínače.

Návrh a výpočty: [`docs/report.md`](docs/report.md), zapojení: [`docs/netlist.md`](docs/netlist.md), BOM: [`docs/bom.csv`](docs/bom.csv),
výpočet 50Ω GCPW: [`calc/calc_gcpw.py`](calc/calc_gcpw.py) (numpy, běží asi 8 min), výstup [`calc/gcpw_out.txt`](calc/gcpw_out.txt).

| | |
|---|---|
| deska | **33 × 26 mm**, 4 vrstvy **JLC04161H-7628** (1,6 mm), rohy R0,5, 4× otvor Ø2,7 mm (M2,5) 2,6 mm od rohů |
| RF | 50Ω GCPW **W 0,321 / S 0,254 mm** na TOP nad GND v L2, řady prokovů podél vedení, výřez v L2 pod SMA |
| osazení | vše na TOP, JLC osadí 23 dílů (13 položek). Ručně se pájí SMA J1–J3 (Samtec SMA-J-P-H-ST-EM1) a lišty J4/J5. D1 se neosazuje (DNP) |
| v1 → v2 | v1 má na zemních padech SMA a D1 thermal relief (report, kap. 3, „Verze 2“). v2 je má plnou mědí, jinak je stejná. DRC čisté až na 2 vědomé výjimky |

<img src="vyroba/TR-SWITCH-13CM-v2_3d_top.png" width="560" alt="Přepínač v2, 3D pohled z EasyEDA">

Schéma: [`vyroba/TR-SWITCH-13CM_schema.png`](vyroba/TR-SWITCH-13CM_schema.png) (v1 i v2 mají stejné).

## Změřeno (v1, malý signál)
LiteVNA 64, 22. 11. 2026, nepoužitý port zakončený 50 Ω. Hodnoty na 2320 / 2340 / 2345 MHz se liší do 0,1 dB.

| | stav RX | stav TX |
|---|---|---|
| vložný útlum | ANT→RX **1,6 dB** | TX→ANT **1,6 dB** |
| útlum odrazu | ANT 15,2 dB, RX 16,2 dB | TX 17,1 dB, ANT 15,7 dB |
| izolace | ANT→TX 68,7 dB | ANT→RX 62,7 dB, **TX→RX 51,7 dB** |
| zakončený port TX | 16,3 dB | – |

- Útlum 1,6 dB (čip 0,8 dB typ. + 2× SMA, 2× DC blok 100 pF, vedení), na mezi 1,5 dB v rámci nejistoty měření ±0,2 dB.
- Přizpůsobení se s kmitočtem zhoršuje (asi 19 dB na 2,0 GHz, 13 dB na 2,7 GHz), indukčně. TDR ukazuje 55–57 Ω
  v oblasti DC bloků a U1, náběh SMA je mírně kapacitní (46–47 Ω). V další verzi zkusit menší DC bloky (10–22 pF C0G).
- Izolace TX→RX 51,7 dB: při 2 W (33 dBm) z PA dorazí na port RX asi **−19 dBm**. O osazení omezovače D1
  rozhodnou výkonové zkoušky.
- Časy přepínání se neměří (datasheet < 0,5 µs), firmware používá konzervativní T_PA_US = 1000 a T2_US = 5000.
- Zatím neměřeno: statická zkouška hradla AND, výkonové zkoušky (20–33 dBm, únik do RX, teplota U1).

## Konektory
| | piny |
|---|---|
| **J1 ANT** (levá hrana) | SMA |
| **J3 RX** (horní hrana) | SMA, D1 (BAT15-04W) jako volitelný omezovač |
| **J2 TX** (dolní hrana) | SMA |
| **J4** 1×6 (k C3, pin 1 dole) | 1 +5V, 2 GND, 3 CTRL_TX, 4 PA_REQ, 5 PA_EN_RB, 6 GND |
| **J5** 1×3 (k PA, pin 1 dole) | 1 PA_EN (+5 V = TX), 2 PA_KEY_N (otevřený drain, sepnuto = TX), 3 GND |

Firmware (GPIO, časování t1/t2, pseudokód): report, kap. 1. Ve firmwaru C3 (`cw-beacon`) to zatím není; experimentální firmware S3 (fork ESP-SDR, větev `s3-trx`) CTRL_TX a PA_REQ řídí, ale se spínačem neověřený.

## Objednávka u JLCPCB
- Gerber `vyroba/TR-SWITCH-13CM-v2_Gerber.zip`, 4 vrstvy, **stackup JLC04161H-7628**, 1,6 mm.
- **Prokovy v padu (EP U1): zvolit zaplnění prokovů (epoxy filled & capped)**.
- Osazení: `TR-SWITCH-13CM-v2_BOM_JLC.csv` + `TR-SWITCH-13CM-v2_CPL_JLC.csv`. V náhledu JLC zkontrolovat
  orientaci U1 (pin 1), U2 a polaritu LED1/LED2.
- Impedance ověřena v kalkulačce JLC: pro JLC04161H-7628 vychází W 0,320 mm (na desce 0,321 mm). Vybrat přesně tuto skladbu, ne variantu s písmenem (7628A…).

Navrženo v EasyEDA Pro (projekt `TR-SWITCH-13CM`). Zdrojový projekt EasyEDA ani skripty, které ho generovaly, tu nejsou.

Licence: CERN-OHL-S-2.0 ([`../LICENSE`](../LICENSE)).
