# Jedna neupravená XIAO ESP32-S3 jako NB transceiver + GPS/PPS – průzkum

11. 11. 2026 · krok 0 (zdroje) hotový, kroky 1–2 (experimenty, závěry) se doplňují · navazuje na
[`../nb-s3-trx-report.md`](../nb-s3-trx-report.md)

Zdroje a přečtené revize:

| Zkratka | Repozitář | Revize | Licence |
|---|---|---|---|
| IZ7PDX | https://github.com/Photoluis/Esp32s3-cam-pdx-datv-beacon | `e182f35` | GPL-3.0 |
| eSpDR | https://github.com/h0m3us3r/eSpDR | `f279bf8` | 0BSD |
| sdr-trx | https://github.com/jochenhammes/esp32-sdr-trx | `e1aebbf`, větev `research/iq-tx` `6de35a5` | 0BSD |
| ESP-SDR | https://github.com/zodoczi/esp-sdr (fork ESPARGOS/esp-sdr), lokálně `fw/esp-sdr` | `4128c24` (release `s3-fw-2026.10.08b`), první commit `e605684` | GPL-3.0-or-later |
| RTX-SA | https://github.com/barisdinc/ESP32-RTX-SA (doplněno 4. 12., krok 6) | `432af85` | 0BSD |

Odkazy na řádky v textu jsou `soubor:řádek` v dané revizi. Pro IZ7PDX:
`https://github.com/Photoluis/Esp32s3-cam-pdx-datv-beacon/blob/e182f356ea863e24d6e43644e6a01834246052f0/<soubor>#L<n>`.

## Shrnutí

- **Vysílat z S3 jde, a to dvěma ověřenými cestami.**
  - **Držený registr** DAC (IZ7PDX, DVB-S2 s MER 20–26 dB): CPU zapisuje jedno slovo I/Q ve smyčce 1–4 MS/s.
  - **Smyčkové přehrávání bufferu** (první commit ESP-SDR): hardware přehrává buffer v bance 2 rychlostí 40/80 MS/s,
    CPU je volné.
- **Přepínání TX↔RX na jednom čipu nikdo nevyřešil.**
  - IZ7PDX („Parrot“) přepíná **rebootem**.
  - sdr-trx nahrává do RAM druhý image, což trvá ~8 s.
  - Doba přepnutí v jednom firmwaru je proto první věc k měření.
  - *Doplněno 4. 12.:* vyřešeno v kroku 1 (ESP-SDR, 4 ms oběma směry). Dva image jsou u sdr-trx volba, ne omezení:
    jeho TX image se po vysílání sám vrací do RX. RTX-SA (krok 6) z toho udělal jeden image s PTT
    (RX→TX ~41 ms, TX→RX ~21 ms).
- **Únik LO ani obraz I/Q nikdo na S3 jako vysílači nezměřil.** Vnitřní kalibrační smyčka TX→RX existuje v ROM S3,
  ale na S3 ji zatím nikdo nespustil.
- **Nejlepší základ je ESP-SDR (GPL).** Má spojitý příjem bez mezer (IQS), který už dnes používá naše webová aplikace.
  Přeladění během streamu trvá ~9 ms. TX z jeho prvního commitu lze vrátit.

## A) Vysílání na S3 (IZ7PDX)

Kód je `firmware/main/rf_s3.c` a `rf_s3.h`. Board diymore ESP32-S3-CAM N16R8, ESP-IDF 6.1, potřebuje 16 MB flash
(`partitions.csv:5-7`) a `CONFIG_ESP_PHY_ENABLE_CERT_TEST=y` (`sdkconfig.defaults:4`).

- **Registry** (rf_s3.c:4-10, 29-33). Adresy jsou podle hlavičky převzaté z `librftest.a` (`dactrig`/`adctrig`)
  a porovnané s C3:
  - `DAC_CTRL 0x60033D64`
  - data `0x3FCD0000` (I bity 0–9, Q bity 10–19, 10bit doplňkový kód; rf_s3.h:11-12)
  - předání banky `0x600C101C` (`MAC_DUMP_USAGE[3:0]=4`)
  - rezervace SRAM `0x3FCC0000–0x3FCE0000`
- **Klíčování** `tx_begin` (rf_s3.c:131-143):
  1. `g_phyFuns[47](1)` (vynucený TX)
  2. 3 ms čekání
  3. předání banky
  4. `DAC_CTRL = 0x80000|1`, pak s bitem 31 (run)

  Konec je `tx_end` (rf_s3.c:145-154): `phy_txforce(0)`, `txcal_work_mode()`, RX klid.
- **Držený registr.** CPU přepisuje `DAC_BUF[0]` podle cyklového čítače, smyčka je v IRAM s vypnutými přerušeními
  na core 0 (rf_s3.c:182-217, 304-311).
  - Rychlost 1/2/4 MS/s, výchozí 2 MS/s (main.c:587-589).
  - Při 4 MS/s zbývá 60 cyklů na vzorek a ~1/3 vzorků přijde pozdě (docs/TEST_SR_20261101.md:14-15).
- **Obrazy.** ZOH dává obrazy na LO + f ± k·fs. Repo je neměří, jen vyžaduje pásmovou propust (README.md:59).
- **Ladění.**
  - Uživatelský rozsah 2300–2450 MHz (rf_s3.h:7-8).
  - `set_chanfreq` + `phy_set_freq(MHz, kHz)` (rf_s3.c:114-127).
  - Krok PLL 30 MHz/65536 = 457,8 Hz (`pll_hz`, rf_s3.c:90-103).
  - NCO je 32bitový fázový akumulátor nad tabulkou 1024 cos, rozlišení fs/2³² (rf_s3.c:176-217).
- **Výkon.** Jen digitální amplituda 1–480 kódů (480 = „0 dB“), komprese nad ~430 (rf_s3.h:9; beacon_cfg.c:26-33).
  Výkon v dBm není kalibrovaný.
- **Kalibrace PHY.**
  - Jen ta z `esp_wifi_start` při bootu (rf_s3.c:55-88).
  - Po použití AP je rádio „špinavé“ a další TX jde až po rebootu (web_ui.c:28,265; main.c:83-92).
  - Únik LO se ručně koriguje `dci/dcq` ±100 kódů, a to jen u QPSK (rf_s3.c:284; beacon_cfg.c:216-218).
  - **Čísla úniku LO a obrazu I/Q v repu nejsou.**
- **Kvalita.**
  - MER 20,3–26,0 dB, nejlépe 26,0 dB při −9,6 dB (docs/TEST_MER_20261030.md:19-30).
  - Komprese nad −3,5 dB (tamtéž, ř. 52-56).
  - Chyba kmitočtu ≈ −2 kHz na 2375 MHz, tj. 1 ppm (tamtéž, ř. 61-63).
- **Co převzít pro NB.**
  - CW na offsetu NCO: `pdx_rf_tx_tone` (rf_s3.c:212-238). Klíčovat amplitudou, ne `tx_begin`, protože ten má 3 ms.
  - SSB z hostu: vzor `pdx_rf_tx_qpsk_ring` (rf_s3.c:343-410). Ring plní core 1, core 0 ho čte podle termínů;
    50 kS/s se interpoluje na 1–2 MS/s.

## B) Příjem a přepínání (Parrot, IZ7PDX)

- **TX→RX i RX→TX se dělá rebootem.**
  - `reboot_and_run("PARROTPAUSE …")` / `("PARROTREPLY …")` → `esp_restart` (main.c:137-152, 508-531).
  - Hlavička to říká přímo (rx_s3.h:11-12).
  - Stav přežije v RTC RAM, po bootu znovu proběhne `pdx_rf_init` s kalibrací PHY (main.c:1135).
- **Doba přepnutí v ms není uvedená.**
  - Naladění RX ~25 ms (docs/PARROT_P1.md:9).
  - Prvních 1,5 s RX má falešné hrby a zahazuje se (main.c:435,450-451).
  - Odpověď přijde za 30–45 s, ale to dominuje dekódování DVB-S2.
  - Přepnutí bez rebootu je otevřený bod (docs/PARROT_P0.md:68).
- **RX** (`rx_s3.c`):
  - Vlastní PLL přes regi2c `0x62/0x63` + sken 512 kódů VCO (rx_s3.c:76-118).
  - `configure_rx` vypne AGC, vynutí zisk a nastaví `DUMP_CONFIG=0x000C2040` (rx_s3.c:150-180).
  - Dump 16 MS/s, ping-pong bank A/B (`0x3FCC/0x3FCD0000`) po 12288 párech, sentinely z sdr-trx, CIC na 1–2 MS/s,
    int8 (rx_s3.c:202-221, 495-613).
  - Data jdou do 2s bufferu v PSRAM (main.c:94,762-764) a ven přes UART 230 kbd (main.c:825-850).
  - Interní spury na 2368,000 a 2375,8–2376,2 MHz (PARROT_P1.md:13-14).
- **Spojitý NB příjem** by s tímto enginem principiálně šel, ale firmware dělá jen dávky. ESP-SDR (D) to už umí.

## C) eSpDR a esp32-sdr-trx

| | eSpDR | esp32-sdr-trx |
|---|---|---|
| Licence | 0BSD | 0BSD; NOTICE: postaveno na eSpDR, linkuje `libphy.a` |
| Umí | **jen RX**, 80 MS/s přes 16 GPIO do FPGA a USB3 (README:9-10, 28) | **RX** `espdr-rx` (rtl_tcp 250/333 ksps) a **TX** `espdr-tx` (polární FM/USB/LSB/RTTY) |
| Stav | 3 commity, testbench RTL, docs RADIO.md / LO-EXTENSION.md / CLOCK-SYNC.md | 39 commitů, rc1–rc4, 55 testů, RX „stable, 1 deska“, TX „experimental“ |

V ESP32-ATV je submodul `third_party/ESP32-DATV-RX` (https://github.com/ok1cdj/ESP32-DATV-RX, BSD-3) a ten obsahuje
sdr-trx ve složce `esp32-sdr-trx/` (0BSD, + `cs4.patch` pro 500 ksps).

- **Dump engine.**
  - Řízení `0x60033D5C` (bit 31 run, bit 16 = 16 MS/s, `0x24000` kruh 16384 párů), zápisový index `0x60033D60`,
    výběr bytů `0x60033D90` (sdr-trx board.h:32-38; eSpDR RADIO.md:41-84).
  - Banky `0x3FCB/CC/CD/CE0000`, z nichž banka 3 překrývá data ROM. Přístup jen po 32 bitech.
  - Konvence LO − RF.
- **PLL.** `960 MHz + 30 MHz·W/65536`, krok 457,76 Hz; v režimu 5/6 krok 381,47 Hz. Pokrytí ~1,84–2,79 GHz
  (RADIO.md:162-223).
- **Polární TX** (TX-RESEARCH.md, internals.md:177-230):
  - Testovací tón PHY `start_tx_tone_step`.
  - Kmitočet přes nízký byte SDM (457,8 Hz, ±44 kroků).
  - Amplituda kódem v `0x60006040[17:10]`: 0,28 dB/krok, rozsah 17,9 dB.
  - SSB: nežádoucí postranní pásmo 61–63 dB, IM3 33 dB.
  - **RX a TX jsou dva RAM image**, přepnutí přes `esptool load-ram` ~8 s (TX-RESEARCH.md:330-352).
    Je to záměr (RX image bez kódu TX, málo RAM). `radio_tx_run()` po vysílání přijímač znovu nastaví sám
    (radio.c:733-734), takže poloviční duplex v jednom image funguje, viz krok 6.
- **I/Q playback `0x60033D64`** (TX-RESEARCH.md:374-473; research/iq-tx `docs/research/IQ-TX-PHASE-A.md`):
  - Bity: 13:0 počet−1, 15 rychlost 40/80 MS/s, 18 hotovo, 19 „hold“, 31 run. Buffer v bance 2.
  - Bit 18 `0x60006040` (generátor tónu) musí být po klíčování vynulovaný.
  - Zrcadlo je 33 dB, s předkorekcí `Q' = 1,010 Q − 0,055 I` 62 dB.
  - TX filtr `0x67` reg 12/13; lineárně do ~200/511.
- **Rozpor v bitu 19.** sdr-trx ho nazývá „hold“, ale první commit ESP-SDR ho používá jako **smyčku**:
  - `e605684:main/continuous_replay.h:87-88`: `ctrl=0x80080000|n` = „unlimited replay“.
  - `e605684:main/s3_main.c:204`: opakování `(1<<19)|(repeats<<20)`.
  - Na C5 je dvojče tohoto registru zdokumentované s bitem 19 jako loop.
  - **Ověřuje se v kroku 1.**

### Vnitřní smyčka TX→RX (kalibrační loopback)

- **ROM S3 exportuje funkce pro loopback** (esp-idf `components/esp_rom/esp32s3/ld/esp32s3.rom.ld:1236-1299`):
  `rom_loopback_mode_en` (0x40005da8), `rom_set_loopback_gain` (0x40005ef8), `rom_dc_iq_est`,
  `rom_iq_est_enable/disable`, `rom_set_cal_rxdc`, `rom_en_pwdet`, `rom_set_tx_dig_gain`, `rom_iq_corr_enable`.
- **`libphy.a` S3 obsahuje kalibrační funkce:** `txdc_cal_v70`, `txiq_cal_init`, `rfcal_txiq`, `txiq_get_mis_pwr`,
  `rfcal_rxiq`, `pwdet_tone_start`, a také značku `LB_TXIQ`.
- **Na C61/S31 ji ESP-SDR provozoval** (`e605684:main/modem.c:37-55, 610-701`): `phy_loopback_mode_en(1)`,
  `phy_set_loopback_gain`, zdroj tón nebo přehrávání.
- **Na S3 to nikdo nezkoušel.** Jediné interní měření TX je zatím detektor výkonu `txtone_linear_pwr()`, který vrací
  jedno číslo bez kmitočtu.
- **Omezení:**
  - Přehrávání i záznam používají jeden registr bank.
  - Únik LO TX padá v loopbacku na DC přijímače, takže jde měřit jen rozdílově (klíčováno/neklíčováno, krokování
    korekce).
  - Obraz zahrnuje i nesymetrii RX, takže nejdřív kalibrovat RX.
  - Loopback neřekne nic o anténní cestě.

## D) ESP-SDR (ESPARGOS, GPL) – dnešní přijímač

- Používá stejný dump engine (`main/targets/esp32s3/receiver.c:154-201`, `main/common/ring_capture.c:103-109`),
  ale nad plným ESP-IDF s Wi-Fi v promiskuitním režimu (receiver.c:468-486).
- **Ladění** přes knihovnu PHY `set_chanfreq` + `set_rf_freq_offset` (receiver.c:52-64). Při změně MHz se volá
  `rx_recalibrate` (rx_recalibration.c:120-195).
- **Ring ve 3 bankách** `0x3FCB–0x3FCE0000` bez ROM banky, přepínání po 12288 párech (ring_capture.h:19-29).
- **IQS:** decimace 64–1024 (250–15,6 kS/s), 4/8/16 bitů, dvoustupňový FIR na core 1.
  - Rámec nese 64bitový index vzorku, příznaky mezery/ztráty a CRC32 (docs/iq-stream.md:11-73).
  - Mode 2 = posun +fs/4 (LO 4 MHz pod středem, DC mimo pásmo).
- **Přeladění `T`** během streamu: jen PLL, ~9 ms včetně restartu běhu (receiver.c:215-227, 336-351).
- **TX dnes chybí** (test `tests/test_receive_commands.py:53-56` čeká `ERR`). První commit `e605684` měl na S3
  přehrávání, smyčku a CW; odstraněno v `ab76232`.
- **Proti IZ7PDX:** spojitý stream s počítadlem vzorků, USB, rychlé přeladění a už funguje s `web/`.
  → **Základ pro jednodeskový TRX.**

## E) Licence – co lze převzít do GPL projektu

| Zdroj | Licence | Do GPL | Poznámka |
|---|---|---|---|
| ESP-SDR | GPL-3.0-or-later | ano | základ forku `fw/esp-sdr` větev `s3-trx` |
| IZ7PDX | GPL-3.0 (`rx_lo_plan.h` 0BSD) | ano, s uvedením autora | TX popisuje jako „port metody SP8ESA, napsáno od nuly“, adresy z `librftest.a` |
| eSpDR, esp32-sdr-trx | 0BSD | ano | znalosti registrů, sekvence |
| ok1cdj/ESP32-DATV-RX | BSD-3-Clause | ano | obal sdr-trx |
| esp-dsp, části ESP-IDF | Apache-2.0 | ano (GPL-3 je kompatibilní) | |
| ESP32-DATV-SA (C3 fork) | PolyForm Noncommercial | **ne** | pro S3 nečíst, nekopírovat |
| `libphy.a`, `librftest.a`, ROM | binárky Espressif | linkuje se, stejně jako dnes | |

TX pro S3 vzniká z GPL/0BSD zdrojů (ESP-SDR `e605684`, IZ7PDX, dokumentace sdr-trx), s odkazem na autory v hlavičce.

## F) GPS / PPS (návrh, navazující úkol)

### Piny XIAO ESP32-S3 Plus
Zdroj: Seeed wiki *XIAO ESP32-S3 Plus Pin Map*, datasheet ESP32-S3 v2.2, tabulka 2-2.

| Funkce | Pin | Poznámka |
|---|---|---|
| PPS → MCPWM capture | **D0 / GPIO1** | sériový odpor 100–330 Ω; záloha D3 / GPIO4 |
| GPS TX → UART1 RX | **D7 / GPIO44** | |
| UART1 TX → GPS RX | **D6 / GPIO43** | konzole na USB-JTAG; text ROM po resetu GPS ignoruje |
| CTRL_TX (T/R spínač) | **D8 / GPIO7** | pull-down |
| PA_REQ (do hradla AND) | **D9 / GPIO8** | pull-down |
| LNA_EN | **D10 / GPIO9** | pull-down |

Nepoužívat:
- GPIO0 a GPIO3 (strapping; GPIO3 je D2)
- GPIO19/20 (USB)
- GPIO26–37 (flash/PSRAM, nevyvedené)
- GPIO10 („ADC_BAT“ bez děliče)

GPIO1–14 mají po zapnutí ~60 µs log. 0, což je s pull-down bezpečné.

### Měření kmitočtu krystalu
- **MCPWM capture na S3 má jediný zdroj hodin, APB 80 MHz** (`clk_tree_defs.h:299-307`). Tik je 12,5 ns.
- APB jde z BBPLL a ta z krystalu, takže **rozdíl dvou záchytů měří přímo chybu krystalu**.
- Hrana se latchuje v hardwaru, latence ISR nevadí. 32bitový čítač přeteče po 53,7 s.
- API: `mcpwm_new_capture_timer` → `mcpwm_new_capture_channel(gpio, pos_edge, prescale=1)` → `on_cap` callback.
- ETM na S3 není. GPTimer by měl jitter ISR.
- **Výpočet:**
  - δ = (N − 80·10⁶·T)/(80·10⁶·T) přes okno T = 10–30 s.
  - Odlehlé hodnoty (chybějící nebo dvojitý pulz, |ΔN − 80e6| > 2000) zahodit.
  - Medián z 5 a pak EMA nebo jednoduchý Kalman (stav: δ, dδ/dt).
  - Holdover: poslední δ + trend, příznak „bez PPS“.
- **Přesnost.** PPS jitter je ~30 ns RMS (M8N), takže na 10 s je to ≈ 4 ppb ≈ 10 Hz na 2320 MHz.
  - Korekce qErr (UBX-TIM-TP) jen s NEO-M8T/LEA-M8T. M8N qErr nedává (N8UR, TAPR 2020).
  - Pro korekci kmitočtu stačí NEO-M8N.
- **Použití:**
  - Jeden krystal, takže jedna korekce platí pro NCO TX i RX (posun `FOFS`/NCO).
  - Index vzorku IQS na hraně PPS přenášet jako značku ve streamu: časování OOK48 na UTC a značky pro hosta.
- **Jádra.**
  - Core 1: smyčka RX ringu, resp. TX.
  - Core 0: USB, příkazy, callback PPS (běží jednou za sekundu; hodnota je latchovaná, takže se nepočítá s latencí).
- **Hardware:**
  - NEO-M8N (nebo NEO-6M), TIMEPULSE 3,3 V CMOS, sériový odpor 100–330 Ω u zdroje.
  - **Žádné RC**: pomalá hrana zvyšuje jitter.
  - Napájení ~25–40 mA z 3V3 XIAO.
  - Nastavení: UBX-CFG-TP5 (1 Hz, `lockGnssFreq`, `alignToTow`, bez pulzu bez fixu), uložit přes CFG-CFG.

## Jedna deska, nebo dvě (napojení PA a LNA)

Podle [`../nb-cw-ssb-13cm.md`](../nb-cw-ssb-13cm.md) kap. 9 (ř. 357-387):

| | Jedna S3 (TRX) | Dvě desky (TX + RX) |
|---|---|---|
| RF spínače | **2**: malý SPDT u čipu (PA / LNA) + HMC8038 u antény | **1**: HMC8038 u antény |
| Řízení | CTRL_TX, PA_REQ, LNA_EN z jednoho čipu, sekvence ve FW | dva čipy, sekvence přes oba (nebo hardware) |
| Kmitočet | jeden krystal → TX a RX koherentní, jedna korekce PPS | dva krystaly → bez TCXO/PPS na obou nekoherentní |
| Přepnutí | doba přepnutí ve FW (měří krok 1) | okamžité, RX běží dál i při TX (příposlech) |

Rozhodnutí podle výsledků kroku 1.

## Krok 1 – experimenty

Sestava: XIAO ESP32-S3 Plus bez úprav (MAC 28:84:85:8A:C1:78), U.FL → 30 dB → tinySA Ultra+.
Firmware: fork ESP-SDR `fw/esp-sdr`, větev `s3-trx`, soubor `main/targets/esp32s3/s3_tx.h` (GPL), build s ESP-IDF 6.1.
Klient: `tools/s3trx.py`. Úrovně jsou na konektoru S3 (útlum 30 dB přičten), přesnost tinySA ±1–2 dB.

### Vysílání na S3

- **Jak se klíčuje.** `g_phyFuns[47](1)` (vynucený TX), pak `stop_tx_tone(1)` (generátor tónu vypnutý) a předání
  banky 2. Takto to dělá IZ7PDX.
  - Varianta z prvního commitu ESP-SDR přes `esp_phy_wifi_tx_tone()` **nevysílala**: ta funkce jen zařadí požadavek
    pro testovací úlohu PHY. Navíc její parametr 80 znamená útlum 20 dB.
- **Bit 19 `0x60033D64` = hardwarová smyčka.**
  - `TXLOOP` přehrává buffer 16 000 slov při 40 MS/s donekonečna a CPU je volné, takže příkazová smyčka i USB běží dál.
  - Rozpor „hold vs loop“ (C) je tím vyřešen: **loop**.
  - Offset tónu je ale omezený na k·fs/n (pro 40 MS/s po ~2,4 kHz). Přesně 100 kHz jde.
- **Držený registr (`TXHOLD`, CPU NCO 2 MS/s, přerušení vypnutá) funguje také.** 8 000 000 vzorků, 0 pozdních,
  max. zpoždění 15 cyklů. Offset jde nastavit na libovolné Hz, takže je to cesta pro SSB z hostu.
- **Výkon** (offset +100 kHz, 2320,2 MHz):

  | amp | nosná | únik LO | obraz I/Q |
  |---|---|---|---|
  | 50 | +3,7 dBm | −29 až −31 dBc | −32 dBc |
  | 150 | +12,7 dBm (začíná komprese) | −43 dBc | −21 až −23 dBc |

  Grafy: `lo_loop_amp50.png`, `lo_hold_amp50.png`, `lo_loop_amp150.png`. Oba režimy dávají stejné spektrum.
- **Kmitočet.** Krystal XIAO spolu s tinySA ukazuje −5 až −7,7 ppm (−12 až −18 kHz na 2320 MHz). Po několika minutách
  střídavého vysílání se ustálí na −7,55 ppm (±0,02 ppm).

### Únik LO a jeho stabilita po resetu (10×, amp 50)

`reset10_amp50.csv`: po každém resetu se změřil únik a obraz a hledala se nula korekcí `TXDC` (DC v kódech DAC).

| | průměr | rozsah |
|---|---|---|
| únik LO bez korekce | −28,5 dBc | −25,0 až −32,5 dBc (absolutně −22 až −29 dBm) |
| obraz I/Q | −31,7 dBc | −30,5 až −33,0 dBc |
| nula I / Q (kódy) | −1,1 / −1,5 | I 0…−3, Q −1…−3 |
| po vynulování | | −32,5 až −48,5 dBc |

`reset10_amp50_dc-1-1.csv`: pevná korekce `TXDC −1 −1` při 10 resetech dala únik **−38,5 dBc průměrně**
(−30,5 až −48,5 dBc).

**Závěr.**
- Kalibrace PHY při startu (z NVS, `CONFIG_ESP_PHY_CALIBRATION_MODE=0`) drží únik do ~1–3 kódů DAC. Nula se mezi
  resety pohybuje o ±1 kód, tedy podobně jako u C3, jen z lepšího výchozího stavu.
- Jemnost korekce omezuje **kvantizace DAC**: 1 kód při amp 50 ≈ −34 dBc. Pevná korekce v NVS zlepší průměr o 10 dB,
  ale nejhorší případ zůstane ~−30 dBc.
- Na −45 dBc a níž je potřeba (a) korekci jemnější než 1 kód (dither DC v bufferu, větší amp při menším analogovém
  zisku) a (b) měření při každém startu, a to vnitřní smyčkou TX→RX nebo přijímačem S3 po TX.

### Vliv kalibrace PHY při startu

Únik bez korekce (amp 50, 6–10 resetů):

| Režim (`CONFIG_ESP_PHY_CALIBRATION_MODE`) | Soubor | Únik průměr | Rozsah | Nula I / Q |
|---|---|---|---|---|
| částečná + data z NVS (výchozí, 0) | `reset10_amp50.csv` | −28,5 dBc | −25,0 až −32,5 | −1,1 / −1,5 |
| plná při každém bootu (`PHYCAL ERASE` před resetem) | `reset6_fullcal.csv` | −30,7 dBc | −28,5 až −34,0 | −0,7 / −1,0 |
| žádná, jen data z NVS (1, `sdkconfig.defaults.calnone`) | `reset6_calnone.csv` | −31,7 dBc | −28,5 až −35,0 | −0,7 / −1,0 |
| 10× klíčování v jednom bootu, `TXDC 0 0` | (měřeno skriptem) | −30,0 dBc | −27,5 až −32,5 | |
| 10× klíčování v jednom bootu, `TXDC −1 −1` | (měřeno skriptem) | −38,0 dBc | −35,5 až −42,0 | |

- **Režim kalibrace PHY na únik prakticky nemá vliv.** Rozdíly jsou v rámci rozptylu.
- **Rozptyl ±2,5 dB vzniká při každém klíčování**, i v rámci jednoho bootu. Nula se drží u (−1, −1) ±1 kód.
- Obraz I/Q je ve všech režimech −30,5 až −33,5 dBc. Kalibrace PHY ho tedy neřeší a musí se řešit předkorekcí I/Q
  ve vzorcích (sdr-trx: 33 → 62 dB).

### Přepínání TX ↔ RX na jednom čipu

`switch5.csv` a měření latence. Vše bez rebootu a v jednom firmwaru.

| Krok | Čas |
|---|---|
| RX → TX (`TXLOOP`, firmware: tune + vynucený TX + start enginu) | **4,0 ms** (stejné MHz), 22,8 ms při změně MHz (`rx_recalibrate`) |
| výpočet bufferu tónu (`TXLOOP`) | 30–60 ms; u `TXHOLD` ~1 ms. Lze počítat předem. |
| TX → RX (`TXOFF`, firmware) | **4,0 ms** (z toho 3 ms čekání v `prepare_rx`) |
| TXOFF → první rámec IQS (62,5 kS/s) | **21 ms** stejné LO, **45 ms** s RX LO o 4 MHz níž (přeladění + rekalibrace RX) |

- Příjem po TX (5 cyklů): výkon šumu ±0,4 dB, DC ±0,1 dB, spur stejný, 0 mezer ve streamu.
  **RX se po TX nemění.**
- Kmitočet TX mezi cykly kolísá o stovky Hz, což je zahřívání (viz drift).
- Zrychlení: držet RX kalibraci pro TX i RX MHz (dnes je cache jen pro jednu hodnotu), zkrátit 3ms čekání. Odhad
  TX→RX < 10 ms.

### Drift krystalu

30min měření od studeného startu (volně / na kovové desce) je **odloženo**, protože kovová deska zatím není.
Nástroj je připravený: `tools/s3trx.py drift --duration 1800 --note "free, cold start" -o docs/s3-trx/drift_free`
(kmitočet nosné z tinySA a teplota čipu `TEMP?` každých 10 s).

Krátká zkouška (25 s, deska předtím v RX):
- čip v klidu 58 °C, po zapnutí TX 65 → 71 °C za 20 s;
- kmitočet −5,6 → −7,7 ppm za 15 s (≈ −5 kHz na 2320 MHz), pak se ustálí na −7,55 ppm;
- ustálený stav během série resetů: ±0,02 ppm.

**Krystal XIAO se ohřívá od čipu, takže začátek každého vysílání ujede o ~2 ppm.** Pro CW to nevadí, pro
SSB/OOK48 to vyžaduje korekci (PPS + teplota čipu) nebo stálé předehřátí (RX běží stále, TX přidá ~13 °C).

### Fázový šum – postup měření

Cíl: porovnat krystal XIAO S3 s deskou s TCXO (C3/S3 se společnou TCXO).

1. **Signál.** Nosná `TXLOOP 2320 100 100000 50 0 40` (2320,2 MHz, +4 dBm), přes 30 dB → přístroj (−26 dBm).
   Druhý případ: C3 na TCXO `CW SET 2320.2 …` se stejnou úrovní. Před měřením obě desky ≥10 min v provozu (drift).
2. **Rigol DSA1030.** Center 2320,2 MHz.
   - Pro offsety 1, 3, 10, 30, 100 kHz span 2,5× offset, RBW ≤ offset/30, VBW = RBW/10, detektor Sample, Avg 16.
   - Odečíst marker noise na offsetu (Marker → Function → Noise marker, dBm/Hz) minus úroveň nosné → dBc/Hz.
   - Pod 1 kHz jen orientačně (RBW 10–30 Hz, drift krystalu rozmaže nosnou, viz výše).
   - **Vlastní šum Rigolu** změřit na tracking generátoru 2320 MHz se stejnou úrovní. Pokud je výsledek do 3 dB od
     něj, je to jen horní mez.
3. **tinySA.** `tools/sa_capture.py pn --center 2320.2e6 --ext-att 30 -o docs/s3-trx/pn_xiao` (a `pn_tcxo`).
   Vlastní šum tinySA (~−87 dBc/Hz na 1 kHz) je horní mez.
4. **Bez přístroje (relativně).** Nosnou XIAO přijímat referenční S3 na TCXO (`iqs_record.py`, 62,5 kS/s,
   30 s). PSD po odečtení driftu (fit polynomu fáze) dává šum XIAO + TCXO; TCXO proti C3 změřit stejně.
5. **Zápis.** CSV z obou přístrojů + PNG do `docs/s3-trx/pn_*`, tabulka dBc/Hz na 1/10/100 kHz.

## Krok 2 – závěry a doporučení

### Je jednodeskový TRX na XIAO S3 (bez úpravy krystalu) proveditelný?

**Ano.** Ověřeno na neupravené desce:
- TX funguje dvěma cestami: hardwarová smyčka 40 MS/s (CPU volné) a držený registr (CPU NCO, libovolné Hz).
  Výkon +3,7 dBm při amp 50, ~+12,7 dBm na hranici komprese.
- Přepnutí bez rebootu: RX→TX 4 ms, TX→RX 4 ms ve firmwaru, první vzorky IQS 21 ms (stejné LO) / 45 ms (RX LO o 4 MHz
  níž). RX se po TX nemění.
- Únik LO bez kalibrace −30 dBc ±2,5 dB, obraz −32 dBc. Obojí je lepší nebo stejné jako C3.

**Rizika a omezení.**

| Riziko | Stav | Co s tím |
|---|---|---|
| drift krystalu při TX (~2 ppm za 15 s) | změřeno krátce, 30 min odloženo | PPS + teplota čipu; nebo TCXO; pro CW nevadí |
| absolutní kmitočet (−7,5 ppm ≈ −17 kHz) | změřeno | korekce PPS (krok F), do té doby ruční `FOFS`/offset |
| únik LO −30 dBc, rozptyl ±2,5 dB při každém klíčování | změřeno | korekce TXDC (−38 dBc), jemnější než 1 kód, větší amp |
| obraz I/Q −32 dBc | změřeno | předkorekce I/Q v bufferu (sdr-trx: 62 dB) |
| obrazy ZOH u drženého registru (±fs = ±2 MHz) | neměřeno (smyčka 40 MS/s je nemá blízko) | pro CW smyčka; pro SSB interpolace + filtr pásma |
| smyčkový režim jen offsety k·fs/n (~2,4 kHz) | změřeno | LO po 457,8 Hz + 100 kHz offset; Hz přesně jen v `TXHOLD` |
| fázový šum krystalu XIAO | neměřeno | postup výše |

### Kalibrace úniku LO s jednou deskou – doporučení

- **(a) Vnitřní kalibrace PHY stačí?** Ne. Dává ~−30 dBc nezávisle na režimu (plná, z NVS, žádná).
- **(c) Jednorázově tinySA + NVS.** Pevná korekce `TXDC −1 −1` dává **−38 dBc průměrně, nejhůř −30 dBc**. To je
  levný první krok: uložit (I, Q) do NVS na desku.
- **(b) Vlastní měření přes RX čipu.** Doporučené pro −45 dBc. Rozptyl vzniká při každém klíčování, takže korekce se
  musí měřit **po klíčování**. Nabízí se:
  - krátké klíčování s RX loopbackem (`rom_loopback_mode_en`, neověřeno na S3);
  - nebo příposlech TX přes přeslech do vlastního RX na začátku vysílání. To u jednoho čipu nejde, protože banka 2
    slouží TX.

  Pokračovat vnitřní smyčkou (C) jako samostatný experiment.
- **Jemnost.** 1 kód při amp 50 ≈ −34 dBc. Pracovat s větším amp (150–200) a výkon srazit až za čipem (útlum/PA), nebo
  ditherovat DC v bufferu smyčky (sub-kódová korekce).
- **(d) Externí měřák při každém startu** není potřeba.

### Plán přenosu CW/SSB z C3 na S3 (GPL)

Rozhraní stejné jako dnes u C3, aby webová aplikace měnila jen port.

| Příkaz (C3 dnes) | S3 implementace |
|---|---|
| `CW SET <Hz> …`, `CW ON/OFF`, `CW SAVE` | LO = PLL (457,8 Hz krok) + offset 100 kHz ve **smyčce** (CPU volné); klíčování obálkou: předpočítané buffery s náběhem (raised cosine 5 ms) přepínané mezi dvěma bankami, nebo `TXHOLD` s obálkou |
| `SSB ON` + I/Q 50 kS/s od hostu | `TXHOLD` (CPU NCO 1–2 MS/s) + interpolace 50 kS/s → 2 MS/s (FIR polyfáze) na core 0; ring plní USB na core 1 (vzor IZ7PDX `pdx_rf_tx_qpsk_ring`) |
| `AMP`, `DC` kalibrace | `TXDC` + uložení do NVS; předkorekce I/Q |
| (nové) RX ↔ TX | `TXOFF` → IQS stream; IQS rámec s příznakem mezery (už existuje) |

Postup:
1. CW s obálkou + `TXDC` z NVS.
2. SSB `TXHOLD` s interpolací.
3. Webová aplikace: jeden port pro TX i RX, PTT = `TXOFF`/IQS.
4. Předkorekce I/Q.
5. PPS.

### GPS/PPS – navazující úkol

Návrh v kapitole F platí:
- MCPWM capture na GPIO1, 80 MHz APB z krystalu;
- δ z okna 10–30 s, korekce NCO pro TX i RX;
- index vzorku IQS na hraně PPS.

Měření driftu ukazuje, že korekce musí počítat s **rychlým ohřevem při TX** (2 ppm za 15 s). Proto:
- PPS měřit i během TX (MCPWM běží nezávisle na smyčce);
- přidat model `δ(T_chip)` z `TEMP?` pro prvních ~20 s vysílání.

### Jedna deska, nebo dvě (PA/LNA)

- **Jedna S3:**
  - jeden krystal, koherentní TX/RX, jedna korekce PPS, méně desek;
  - cena: SPDT u čipu navíc + sekvence CTRL_TX / PA_REQ / LNA_EN z jednoho čipu (piny v kap. F);
  - přepnutí ~20–45 ms je pro CW/SSB/OOK48 v pořádku.
- **Dvě desky (dnešní C3 + S3):**
  - jen jeden spínač u antény, příposlech během TX;
  - ale bez společné TCXO potřebují obě desky vlastní korekci PPS a C3 je PolyForm.

**Doporučení: jedna S3** (GPL, jeden krystal, jedna korekce). Dvoudeskovou sestavu ponechat jako funkční zálohu,
dokud S3 nemá CW s obálkou a SSB.

## Krok 3 – CW maják s obálkou na S3

Firmware `fw/esp-sdr` větev `s3-trx`, `main/targets/esp32s3/s3_cw.h` (GPL, napsáno nově). Má stejné rozhraní jako
CW maják C3 ([`../nb-cw-krok1.md`](../nb-cw-krok1.md) kap. 2) a přidává pár položek.

| Příkaz | Význam |
|---|---|
| `CW` / `CW INFO` | `CW ON <0/1> AUTO … F … NCO … AMP … WPM … CARRIER … RISE … PA … DC i q PPM … FS … LO … LATE … TEXT …` |
| `CW ON` / `CW OFF` | maják zapnout / vypnout (vypne ho i každý příkaz pro RX) |
| `CW SET F 2320.2` | kmitočet nosné, MHz (2300–2450) |
| `CW SET NCO 20000` | nosná − LO, Hz |
| `CW SET AMP 50` | 1..480 |
| `CW SET WPM 15`, `CW SET TEXT …` | rychlost, text (≤ 64 znaků) |
| `CW SET CARRIER 10` | dlouhá nosná po textu, s |
| `CW SET RISE 5` | náběh/doběh, ms |
| `CW SET PA 1` | CTRL_TX GPIO7 → 1 ms → PA_REQ GPIO8 kolem klíčovaného TX (piny z kap. F) |
| `CW SET DC i q` | korekce úniku LO (viz krok 1) |
| `CW SET PPM -7.55` | chyba krystalu (do PPS ruční) |
| `CW SET FS 2000000` | rychlost drženého registru |
| `CW SAVE` / `CW DEFAULTS` | NVS `s3cw` / výchozí hodnoty |
| `CW SET AUTO 1` | maják po zapnutí |

**Jak to funguje.**
- Držený registr DAC a NCO (offset `NCO` od LO), obálka raised cosine na vzorcích, smyčka v IRAM na core 0
  s vypnutými přerušeními.
- Smyčka každých 1024 vzorků kontroluje FIFO USB. Přijatý bajt spustí doběh obálky a příkaz se vykoná.
  Maják pokračuje 300 ms po posledním příkazu znovu od začátku textu.
- LO se žádá v kHz a PLL ho zaokrouhlí dolů na 30 MHz/65536. NCO dorovná zbytek, takže nosná je na F
  v měřítku krystalu. `PPM` přepočítá na skutečné Hz.

**Měření** (amp 50, 2320,200 MHz, PPM −7,55, 15 WPM, RISE 5 ms, 30 dB → tinySA):
- Odezva na příkaz během vysílání 3–9 ms (včetně doběhu 5 ms), `LATE 0` (žádný pozdní vzorek při 2 MS/s).
- Klíčování (`cw_beacon_zerospan.png`, zero span, RBW 10 kHz): tečka 71–89 ms, čárka a mezery 240 ms při rozlišení
  8,9 ms/bod. Text sedí.
- Spektrum s max hold 15 s (`cw_beacon_spectrum.png`): nosná +3,3 dBm, únik LO ~−25 dBc o 20 kHz níž, obraz
  ~−40 dBc o 40 kHz níž.
- **Kmitočet:** během 45 s majáku +1,4 až +3,9 kHz od 2320,200 MHz. Korekce −7,55 ppm byla změřená při nepřetržité
  nosné, ale při střídě majáku je krystal chladnější (≈ −6,5 ppm) a teplota se mění s textem a nosnou.
  → Do PPS počítat s ±1 ppm (±2,5 kHz). Pro příjem CW to stačí.
- V prvním max hold byla úzká čára na 2320,199 MHz (−19 dBm). Zopakovat se nepodařila, s vypnutým majákem není.
- `CW SAVE` + `AUTO 1` po resetu maják spustí (ověřeno).

**Zbývá.**
1. Příjem a dekódování majáku druhou deskou (S3 s TCXO + `cw_analyze.py`). Potřebuje zapojit signál do druhé S3.
2. Webová aplikace pro jednu desku: S3 dnes odpovídá na `CW` stejně jako C3, ale jeden port nejde otevřít dvakrát.
3. SSB přes `TXHOLD` s interpolací.

## Krok 4 – únik LO a teplota, směr dál (11. 11. večer)

### Únik LO drží jen do ohřátí čipu

Firmware drží vysílač zaklíčovaný přes všechny příkazy (`CW OFF` / RX ho uvolní). `CW SET DC` bere zlomky kódu
(1/256, sigma-delta dither). Měření `tools/s3trx.py cwcal` → `cwcal_amp50.csv`:

| Čas od zaklíčování | Teplota čipu | Únik LO (amp 50, bez nové kalibrace) |
|---|---|---|
| 0 s | 70 °C | −31,5 dBc |
| 60 s | 82 °C | −27 dBc |
| 5 min | 92 °C | −23,5 dBc |

- **Únik se mění s teplotou čipu, i když vysílač zůstává zaklíčovaný.** Jednorázová kalibrace po startu na S3
  nestačí.
- Hledání nuly během ohřevu nekonverguje, protože nula se mezitím posouvá.
- Při nepřetržité nosné se čip zahřeje až na 92 °C.
- C3 se chová jinak: nula se tam posouvá jen s resetem, ne s ohřevem.

**Srovnání vysílače:**

| | C3 (TCXO) | S3 (krystal XIAO) |
|---|---|---|
| Obraz I/Q | −48 dBc | −32 dBc |
| Únik LO po kalibraci | −40 až −46 dBc, drží | ujíždí s teplotou |
| Kmitočet | TCXO | −2 ppm za 15 s po zapnutí TX |

→ **Jako vysílač je lepší C3.** S3 by potřebovala předkorekci I/Q, průběžné dolaďování úniku a TCXO nebo PPS.

### GPS 1 PPS – stav a varianty

Firmware `s3_pps.h` (větev `s3-trx`, `a02c2a3`):
- MCPWM capture na GPIO1 (D0), APB 80 MHz z krystalu, záchyt v hardwaru, registr čtený bez přerušení;
- NMEA z NEO-6M přes UART1 RX na GPIO44 (D7), 9600 Bd. UART0 pro příkazy je v tomto buildu vypnutý
  (`sdkconfig.defaults.s3trx`);
- příkazy `PPS?`, `PPS AVG n`, `GPS?`, `GPS RAW?`;
- `CW SET PPM AUTO`: NCO majáku sleduje chybu krystalu při každé hraně PPS.

**Zatím neotestováno s GPS** (NEO-6M se připojí 12. 11.).

**Očekávaná přesnost:** limituje jitter PPS NEO-6M (~30 ns RMS), ne S3 (12,5 ns).

| Okno | Chyba | Na 2320 MHz |
|---|---|---|
| 10 s | ~4 ppb | ~10 Hz |
| 30 s | ~1,5 ppb | ~3 Hz |

**Varianty pro C3 (návrh, nic neimplementováno):**

| | Řešení | Hodnocení |
|---|---|---|
| A | PPS měří S3 na společném TCXO; host posílá C3 `CW SET F` s opravou | doporučeno pro desky s TCXO; firmware C3 beze změny |
| B | PPS přímo na C3 | C3 nemá MCPWM ani capture. Čtení pinu ve vysílací smyčce dá ~0,6 µs, tj. ~20 Hz při okně 30 s. Ale IRAM je plná, rozpočet SSB těsný a jde o změnu v PolyForm forku |
| C | GPSDO: VCTCXO laděné z PWM | potřebuje novou desku TCXO |
| D | **Zpětná vazba přes RF**, neupravené desky: S3 přijímač s PPS zná svůj kmitočet absolutně, měří nosnou C3 (přeslech) a host C3 doladí | žádná úprava desek, firmware C3 beze změny; reakce ~1 s |

**Přijímač S3 s krystalem + PPS:**
- opravu lze dělat digitálně u hosta (posun −f·δ);
- čip při příjmu nemá teplotní skoky;
- index vzorku na hraně PPS dá UTC pro OOK48/FT8.

Zbývá doplnit `pps_poll()` do smyčky ringu (`ring_capture.c`) a značku PPS do streamu IQS.

### Směr

- Uživatel se kloní k **dvoudeskové variantě** (C3 vysílač + S3 přijímač). Vlastní desky má obě na TCXO.
- Úprava na TCXO (odstranění krystalu a kondenzátorů, koax) je ale pro lidi bez vybavení riskantní. Proto zachovat
  i **cestu bez úprav**: S3 s PPS + doladění C3 přes RF (varianta D).

**Další krok po připojení NEO-6M:**
1. `GPS?` / `PPS?`;
2. δ v čase v klidu a při TX (`TEMP?`);
3. vysílání `CW SET PPM AUTO` proti pevnému PPM na tinySA (jen se souhlasem);
4. odhad přesnosti varianty D.

Vysílač S3 je vypnutý (`CW OFF`, `AUTO 0`).

## Krok 5 – C3 s neupraveným krystalem: drift při vysílání (12. 11.)

Testovací XIAO C3 (MAC AC:27:6E:7F:9F:34, krystal bez úprav) s firmwarem `cw-beacon` (`efc2f8d`), CW nosná AMP 50
na 2320,2 MHz, 30 dB → tinySA. Výstupy: `tools/c3_ptt_drift.py`, `c3_plain_drift.csv`, `c3_plain_drift.png`.
Nosná −2,6 až −3,7 dBm. Výchozí chyba krystalu (deska v klidu) −0,68 ppm.

| Fáze | Kmitočet (Hz od 2320,200 MHz) |
|---|---|
| nepřetržitá nosná ze studeného stavu, 0 s | −205 |
| 15 s | −4 482 |
| 60 s | −6 719 (−2,8 ppm), pak se vrací |
| 180 s | −4 415 |
| PTT 10 s zap / 10 s vyp, po zahřátí, uvnitř každé relace | sklouznutí o **300–450 Hz** za 10 s, v pauze zpět |

**Závěr pro SSB s neupraveným krystalem C3:**
- Krátkodobě je krystal v pořádku. Problém je ohřev čipu při vysílání: **první relace sklouzne o kilohertzy**.
- I zahřátý vysílač ujede v každé relaci o stovky Hz. Pro hlas je to znatelné (posun výšky), pro FT8/OOK48
  nepoužitelné.
- Po delším příjmu (minuty) začíná každá relace opět chladnější, takže se skok opakuje.
- C3 se chová podobně jako S3: −2 ppm za 15 s.
- **Bez TCXO je SSB nutné aktivně stabilizovat.**
  - Trvale zaklíčovaný vysílač (PTT jen obálkou a PA) odstraní cyklování teploty.
  - Pomalý zbytek doladí PPS přes přijímač S3 (varianta D). Vliv modulace na teplotu je ještě potřeba ověřit.
- **Desky s TCXO tento problém nemají.**

## Rozhodnutí (12. 11.)

- **Zůstáváme u TCXO:** C3 vysílač + S3 přijímač, obě na TCXO.
- **Stabilizace neupraveného krystalu se nedělá.** Drift po zaklíčování je 0,1–0,3 ppm/s a PPS ho nedohoní.
  FT8/OOK48 by nešly vůbec.
- **GPS PPS později jen pro absolutní kmitočet:** varianta A, S3 měří společné TCXO a host opraví C3.
- Deska TCXO je hotová. Pro ostatní je problém úprava modulu (C3 SuperMini Plus / S3-Zero), ne deska samotná.

## Krok 6 – ESP32-RTX-SA: polární TX a RX v jednom image (4. 12.)

Zdroj: https://github.com/barisdinc/ESP32-RTX-SA, revize `432af85` (repozitář vznikl 3. 12. 2026), 0BSD. Odkazy
`soubor:řádek` jsou ve `firmware/src/` této revize. Je to samostatný transceiver na jedné ESP32-S3-DevKitC-1 (OLED,
enkodér, PTT, mikrofon MAX9814) a obal esp32-sdr-trx (`e1aebbf`), sestavený s `ESPDR_NARROWBAND=1 ESPDR_TX=1
ESPDR_BEACON=1`. Bare-metal, bez ESP-IDF build systému, jen `libphy.a`. Nic jsme neměřili, čísla jsou z jejich README
(PlutoSDR, jedna deska).

### Přepnutí TX ↔ RX

Jeden image, PTT přepíná za chodu. Vlastní kód přepínání je jen tenká vrstva nad sdr-trx (radio.c:742-784):

- **RX → TX** `radio_beacon_tune()` (radio.c:747-762), voláno z `set_frequency()` (main.c:117-136):
  1. `release_receiver()` (radio.c:261-276): zastaví dump engine, vypne RX force a baseband a vrátí PBUS (zisky,
     DC offsety, korekci I/Q) do stavu, v jakém je `configure_receiver()` našel.
  2. `tune_pll(hz)` (radio.c:153-224): zapíše slovo SDM, počká na kalibraci PLL a pak **projde všech 512 kódů
     kondenzátoru VCO** (20 µs na kód) a zafixuje střed nejdelšího zamčeného úseku.
  3. `txcal_debuge_mode()` (`libphy.a`, testovací režim TX PHY). Ten může PLL posunout, proto
  4. `tune_pll(hz)` znovu.
  5. Klíčování `start_tx_tone_step(on, 0, TX_GAIN_WEAKEST, 0, 0, 0)` (radio.c:764).
- **Během TX** se každých 25 µs (40 kHz) zapisuje jen kód zisku do `0x60006040[17:10]` a **dolní byte SDM**
  (`I2C_SDM` reg 5) (radio.c:766-770, main.c:138-153). Změna kmitočtu, která nemění horní dva byty slova, se
  nepřelaďuje (main.c:123-127). Offset se drží v rozsahu bytu 2…253, tj. asi ±57 kHz od středu.
- **TX → RX** `radio_beacon_receive()` (radio.c:772-784): `start_tx_tone_step(0, …)`, `txcal_work_mode()` a
  `reconfigure(true)` (radio.c:348-365). To je znovu `release_receiver()`, `tune_pll()` (sken 512 kódů),
  `configure_receiver()` a 3 ms čekání na bit 5/6 v CKGEN (radio.c:360). LO přijímače je 50 kHz pod dialem.
- **Časy (jejich měření, režim QO-100):** TX → RX 21 ms, RX → TX asi 41 ms. Odpovídá to rozboru: jeden sken
  kondenzátoru ≥ 10,2 ms, RX → TX dělá dva skeny.
- **Srovnání s naším krokem 1** (ESP-SDR, I/Q přes banku 2): 4 ms oběma směry. Nejvíc času u RTX-SA bere plný sken
  VCO při každém přepnutí. Kdyby byl kód kondenzátoru pro TX i RX uložený, šlo by to zkrátit.

### Polární modulace a její kvalita

- **Princip:** testovací tón PHY, amplituda kódem zisku (0,28 dB/krok, rozsah ~18 dB), fáze přes kmitočet (dolní byte
  SDM, krok 457,8 Hz, šum kvantizace tvarovaný zpětnou vazbou 2. řádu na 1/16 kroku) (main.c:138-153).
- **SSB:** analytický signál z 31-tapového Hilbertu na 8 kHz, lineární interpolace na 40 kHz, úhel `z·conj(z₋₁)`
  jako kmitočet a amplituda o jeden vzorek později (main.c:620-632).
  - **Nosná −22 dB je záměrná.** `SSB_CARRIER 0.05` (main.c:60) přidává pilot (−26 dB proti špičce), protože
    obálka s rozsahem 18 dB neumí nulu a fáze u nuly není definovaná.
  - Druhé postranní pásmo −34 dB (LSB −32 dB). sdr-trx udává 61–63 dB; na DevKitC je to výrazně horší.
- **AM** jen zisk, **FM** jen kmitočet (index 2,4 při tónu 1 kHz), **CW** nosná s náběhy 5 ms.
- **Další artefakty, které uvádějí:**
  - fázové skoky ~100° na ~0,5 ms každých ~105 ms (stejné v image sdr-trx, tedy od čipu nebo `libphy.a`);
  - čáry 4–6 kHz pod nosnou −30 dB i v CW;
  - podstavec od kvantizace PLL;
  - spur přesně na 2400,000 a 2440,000 MHz (60 a 61 × 40 MHz), stejný mechanismus jako náš 58 × 40 MHz na 2320,000.
- **Výkon:** jen „mikrowatty“ z PCB antény (číslo nemají). Naše I/Q z C3: +2,5 dBm lineárně.
- **Kmitočet:** krystal DevKitC 55 kHz pod (23 ppm), teplotní model ze sdr-trx (deska 1) na jiné desce −160 Hz za 16 s
  s korekcí, +60 Hz bez ní. S TCXO odpadá obojí.

### Co z toho plyne pro nás

- **Polární TX za I/Q z C3 nevyměníme.** Proti −67/−69 dBc (nosná / druhé postranní pásmo) je −22/−34 dB řádově
  horší a rozsah obálky 18 dB nestačí pro řeč bez pilotu.
- **Jednodeskový S3 TRX přes ESP-SDR (krok 1) je rychlejší** (4 ms proti 21/41 ms) a vysílá I/Q. RTX-SA jen
  potvrzuje, že poloviční duplex na jednom S3 v praxi funguje i s PTT a QO-100 cyklem 200 ms TX / 800 ms RX.
- **Užitečné kousky (0BSD, lze převzít):**
  - sken kondenzátoru VCO se středem zamčeného úseku (radio.c:186-221) jako robustní ladění PLL;
  - čtení teplotního čidla bare-metal (`radio_tx_temp()`, radio.c:544-573);
  - `lo_plan.h` s režimem 5/6 (LO od ~1842 MHz), pro 2320 MHz nepotřebujeme;
  - samostatný panel (OLED + enkodér, nastavení ve flash) jako vzor pro provoz bez PC.
- **Ověřit u nás:** objevují se fázové skoky ~105 ms i v testovacím tónu C3/S3? U I/Q přes banku 2 je tón PHY vypnutý
  (`stop_tx_tone`), takže spíš ne. Stačí delší záznam CW nosné a fázová analýza (`tools/`).

