/* ESP32-C5 NB transceiver (c5nb): the transmitter. GPL-3.0-or-later.
 *
 * Path (ESP32-ATV tx/c5cw, after fedaykinofdune/esp32-C5-sdr-tx): the vendor CW (librftest esp_phy_wifi_tx_tone) tunes the LO to
 * whole MHz and turns the TX chain on, phy_stop_tx_tone(1) stops its tone and leaves the chain on, phy_set_rf_freq_offset adds the
 * kHz; then the DAC takes the TX DC register (TXDC 0x600a0c08: I 9:0, Q 19:10, 10-bit two's complement, bit 26 injects it). A CPU
 * store into it takes 15 cycles; the loops below pace the stores on the cycle counter with interrupts masked. Level = sample x
 * DAC scale (0x600a0c04, one byte per branch); compression from about 1000-1500 of that product (ESP32-ATV).
 *
 * The commands are the ESP32-C3's (fw/ESP32-DATV-SA, branch cw-beacon), so the page drives both the same way:
 *   CW [INFO] | ON | OFF | SET key value | SAVE | DEFAULTS | SEND text
 *       keys F f_MHz (carrier), NCO Hz (carrier - LO), AMP 1..480, WPM 5..60, TEXT ..., CARRIER s 0..600, RISE ms 0.5..20,
 *       PA 0|1 (no PA output here: kept for the page), AUTO 0|1 (the beacon at power-up). The beacon: the text with a raised-cosine
 *       envelope, a long carrier, repeated, from an NCO at CW_FS (the PLL takes whole kHz, the NCO the rest and keeps the carrier off
 *       the LO leakage).
 *   SSB ON    the host streams the analytic signal as int16 I, Q pairs (LE) at SSB_IN_RATE; interpolated linearly to SSB_FS, times
 *       AMP, rotated by the NCO to F; a fill report B7 fill_lo fill_hi underruns every SSB_REPORT_PAIRS pairs; off when the host is
 *       silent for SSB_SILENCE_US (its PTT).
 *   BDC ...   carrier-leakage correction per frequency (ESP32-ATV's table, the C3's commands):
 *       [GET [f_MHz] | i q | SAVE | PUT f_MHz i q | LIST | RESET | TEST on [f_MHz] | off]
 *   TONE kHz [amp]   a tone at the CW LO + kHz for the bench (any byte stops it); SCALE n the DAC scale; PA 0; OFF
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c5_led.h"
#include "c5nb.h"
#include "esp_cpu.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "nvs.h"
#include "soc/soc.h"

#define TXDC_REG 0x600a0c08u
#define TXDC_IQ 0x000fffffu
#define TXDC_INJECT (1u << 26)
#define DAC_SCALE_REG 0x600a0c04u
#define DAC_SCALE_M 0x00ffff00u
#define NVS_NS "c5nb"

static uint32_t scale = 15;
static uint32_t tone_arg;            /* the MHz the vendor CW was started on */
static bool tx_on;
static uint32_t txdc_orig;           /* TXDC with the chain on */
static uint32_t txdc_boot;           /* TXDC after the PHY's start, its I/Q cleared: written back after every run */

static inline uint32_t iq10(int32_t i, int32_t q) {
    i = i < -511 ? -511 : i > 511 ? 511 : i;
    q = q < -511 ? -511 : q > 511 ? 511 : q;
    return ((uint32_t)i & 0x3ffu) | (((uint32_t)q & 0x3ffu) << 10);
}

static inline uint32_t dac_base(void) { return (txdc_orig & ~TXDC_IQ) | TXDC_INJECT; }

static void set_scale(void) {
    REG_WRITE(DAC_SCALE_REG, (REG_READ(DAC_SCALE_REG) & ~DAC_SCALE_M) | (scale << 16) | (scale << 8));
}

static void tx_off(void) {
    if (!tx_on) return;
    REG_WRITE(TXDC_REG, txdc_boot);
    esp_phy_wifi_tx_tone(0, tone_arg, 0);
    tx_on = false;
    led(LED_IDLE);
    rx_radio_lost();
}

/* The LO on lo_khz and the chain on: the vendor CW on the MHz, its tone stopped, then the PLL takes the kHz. */
static void tx_chain_on(uint32_t lo_khz) {
    tx_off();
    REG_WRITE(TXDC_REG, txdc_boot);
    const uint32_t mhz = lo_khz / 1000, khz = lo_khz % 1000;
    esp_phy_wifi_tx_tone(1, tone_arg = mhz, 0);
    phy_stop_tx_tone(1);
    if (khz) phy_set_rf_freq_offset(phy_param[PHY_PARAM_XTAL], mhz, (int)khz);
    set_scale();
    txdc_orig = REG_READ(TXDC_REG);
    REG_WRITE(TXDC_REG, dac_base());             /* 0 0: the leakage alone until the loop's first word */
    ant_set();
    tx_on = true;
    led(LED_TX);
}

/* Plays the n words of w (I/Q fields) over and over at CPU_HZ / step until a byte arrives from the host, or for that many
 * periods (0: no limit). Returns the worst lateness in cycles. */
static uint32_t __attribute__((noinline)) IRAM_ATTR words_run(const uint32_t *w, uint32_t n, uint32_t step, uint32_t base,
                                                              uint32_t periods) {
    uint32_t late = 0;
    const unsigned irq = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t t = esp_cpu_get_cycle_count() + step;
    for (;;) {
        for (uint32_t k = 0; k < n; ++k) {
            uint32_t now;
            while ((int32_t)((now = esp_cpu_get_cycle_count()) - t) < 0) {}
            REG_WRITE(TXDC_REG, base | w[k]);
            if (now - t > late) late = now - t;
            t += step;
        }
        if (usb_serial_jtag_ll_rxfifo_data_available() || (periods && !--periods)) break;
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return late;
}

/* ------------------------------------------------------------ DC correction (BDC; ESP32-ATV tx/c5cw, the C3's commands)
 * The carrier leakage of the DAC / mixer depends on the frequency: "BDC PUT f i q" / "BDC SAVE" keep a table of up to DCT_MAX
 * frequencies (NVS), linearly interpolated, the nearest entry outside it. "BDC i q" sets one by hand for every frequency until BDC
 * SAVE / RESET or a reset. "BDC TEST on [f_MHz]": the corrected leakage alone, for a receiver to null it (the page's Calibrate DC). */
#define DCT_MAX 16
#define DCT_TEST_US 120000000LL
#define DC_RATE 2000000u                /* BDC TEST: 16 words at 2 MS/s */
typedef struct { uint32_t fkhz; float i, q; } dct_entry_t;
static dct_entry_t dct[DCT_MAX];        /* sorted by frequency */
static uint32_t dct_n;
static float dc_hand[2];                /* BDC i q */
static bool dc_by_hand;
static bool dc_test;                    /* BDC TEST on */
static uint32_t dc_test_fkhz;           /* 0: the CW LO */
static int64_t dc_test_until;           /* esp_timer time */
static uint32_t dc_w[16];               /* BDC TEST's words */
static char dc_pending[160];            /* a line BDC TEST read that is not its own */

static bool dc_ok(float i, float q) { return fabsf(i) <= 512.0f && fabsf(q) <= 512.0f; }

static void dc_load(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(dct);
    if (nvs_get_blob(h, "dct", dct, &n) == ESP_OK && n % sizeof(dct_entry_t) == 0) {
        dct_n = (uint32_t)(n / sizeof(dct_entry_t));
        for (uint32_t k = 0; k < dct_n; ++k)
            if (!dc_ok(dct[k].i, dct[k].q) || (k && dct[k].fkhz <= dct[k - 1].fkhz)) dct_n = 0;     /* damaged: ignore it */
    }
    nvs_close(h);
}

/* The correction for f: by hand, else the table, else none. *src: "hand", "table", "none". */
static void dc_for(uint32_t f, float *i, float *q, const char **src) {
    if (dc_by_hand) { *i = dc_hand[0]; *q = dc_hand[1]; *src = "hand"; return; }
    if (!dct_n) { *i = *q = 0.0f; *src = "none"; return; }
    *src = "table";
    uint32_t k = 0;
    while (k < dct_n && dct[k].fkhz < f) ++k;
    if (k == 0 || k == dct_n) { const dct_entry_t *e = &dct[k ? k - 1 : 0]; *i = e->i; *q = e->q; return; }
    const dct_entry_t *a = &dct[k - 1], *b = &dct[k];
    const float t = (float)(f - a->fkhz) / (float)(b->fkhz - a->fkhz);
    *i = a->i + t * (b->i - a->i);
    *q = a->q + t * (b->q - a->q);
}

static bool dct_store(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    const esp_err_t e = dct_n ? nvs_set_blob(h, "dct", dct, dct_n * sizeof(dct_entry_t)) : nvs_erase_key(h, "dct");
    const bool ok = (e == ESP_OK || (!dct_n && e == ESP_ERR_NVS_NOT_FOUND)) && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

/* i q for f into the table (replaces an entry within 50 kHz; the table full: refused). */
static bool dct_put(uint32_t f, float i, float q) {
    uint32_t k = 0;
    while (k < dct_n && dct[k].fkhz + 50u < f) ++k;
    if (k < dct_n && dct[k].fkhz <= f + 50u) {
        dct[k].fkhz = f;
    } else {
        if (dct_n == DCT_MAX) return false;
        memmove(&dct[k + 1], &dct[k], (dct_n - k) * sizeof(dct_entry_t));
        ++dct_n;
        dct[k].fkhz = f;
    }
    dct[k].i = i;
    dct[k].q = q;
    return dct_store();
}

/* DC spread over 16 words by error feedback: whole codes, the mean exact to 1/16 code (the rest: lines at multiples of the
 * rate / 16, far from the signal). */
static void dc_pattern(int32_t *d, float dc) {
    float e = 0.0f;
    for (uint32_t j = 0; j < 16u; ++j) {
        d[j] = (int32_t)lroundf(dc + e);
        e += dc - (float)d[j];
    }
}

/* ------------------------------------------------------------ CW */
#define CW_FS 2000000u                  /* DAC samples per second: 120 CPU cycles a sample */
#define CW_BLOCK 16u                    /* samples per envelope step (8 us) */
#define CW_CHECK 4u                     /* blocks between looks at USB */
#define CW_SIN_BITS 12u
#define CW_SIN_N (1u << CW_SIN_BITS)
#define CW_TEXT_MAX 64u
#define CW_RUNS_MAX 1024u
_Static_assert(CPU_HZ % CW_FS == 0, "CW_FS must divide the CPU clock");

typedef struct {
    uint8_t autostart, pa;
    uint16_t amp;                        /* DAC codes */
    uint64_t fhz;                        /* carrier, Hz (5.9 GHz does not fit 32 bits) */
    int32_t nco_hz;                      /* carrier - LO */
    uint8_t wpm, pad;
    uint16_t carrier_s;
    uint16_t rise_100us;                 /* envelope rise / fall time */
    char text[CW_TEXT_MAX + 1];
} cw_cfg_t;

static const cw_cfg_t cw_defaults = {
    .autostart = 0, .pa = 0, .amp = 100, .fhz = 2320050000u, .nco_hz = 20000, .wpm = 15, .carrier_s = 10, .rise_100us = 50,
    .text = "VVV DE NOCALL",
};
static cw_cfg_t cw_cfg;
static bool cw_on;

static void cw_load(void) {
    cw_cfg = cw_defaults;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        cw_cfg_t c = cw_defaults;
        size_t n = sizeof(c);
        if (nvs_get_blob(h, "cw", &c, &n) == ESP_OK && n == sizeof(c)) {
            c.text[CW_TEXT_MAX] = 0;
            cw_cfg = c;
        }
        nvs_close(h);
    }
    cw_on = cw_cfg.autostart;
}

static bool cw_save(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_blob(h, "cw", &cw_cfg, sizeof(cw_cfg)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

static void cw_say(void) {
    say("CW ON %u AUTO %u F %.3f NCO %ld AMP %u WPM %u CARRIER %u RISE %.1f PA %u TEXT %s\r\n", (unsigned)cw_on,
        (unsigned)cw_cfg.autostart, cw_cfg.fhz / 1e3, (long)cw_cfg.nco_hz, (unsigned)cw_cfg.amp, (unsigned)cw_cfg.wpm,
        (unsigned)cw_cfg.carrier_s, cw_cfg.rise_100us / 10.0, (unsigned)cw_cfg.pa, cw_cfg.text);
}

/* The LO for the settings (kHz), 0 when the carrier or the LO is outside the range. */
static uint32_t cw_lo_khz(const cw_cfg_t *c) {
    const int64_t lo = ((int64_t)c->fhz - c->nco_hz + 500) / 1000;
    if (c->fhz < FMIN_KHZ * 1000ull || c->fhz > FMAX_KHZ * 1000ull || lo < FMIN_KHZ || lo > FMAX_KHZ) return 0;
    return (uint32_t)lo;
}

/* The frequency the DC correction is for now: BDC TEST's, else the CW LO. */
static uint32_t dc_fkhz(void) {
    if (dc_test && dc_test_fkhz) return dc_test_fkhz;
    const uint32_t lo = cw_lo_khz(&cw_cfg);
    return lo ? lo : (uint32_t)(cw_cfg.fhz / 1000u);
}

static void dc_say(uint32_t f) {
    float i, q;
    const char *src;
    dc_for(f, &i, &q, &src);
    say("BDC %.3f %.3f (%s) F %lu TEST %u\r\n", (double)i, (double)q, src, (unsigned long)f, (unsigned)dc_test);
}

static const char *cw_code(char c) {
    static const char *const az[26] = {".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--",
                                       "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--.."};
    static const char *const d09[10] = {"-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...", "---..", "----."};
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (c >= 'A' && c <= 'Z') return az[c - 'A'];
    if (c >= '0' && c <= '9') return d09[c - '0'];
    switch (c) {
    case '/': return "-..-.";
    case '?': return "..--..";
    case '.': return ".-.-.-";
    case ',': return "--..--";
    case '=': return "-...-";
    case '-': return "-....-";
    case '+': return ".-.-.";
    default: return NULL;
    }
}

/* Keying as runs of blocks: > 0 key down, < 0 key up; adjacent runs of the same sign merge. */
typedef struct { int32_t *r; uint32_t n, max; bool ok; } runs_t;

static void run_add(runs_t *R, int32_t len) {
    if (!len || !R->ok) return;
    if (R->n && (R->r[R->n - 1] > 0) == (len > 0)) { R->r[R->n - 1] += len; return; }
    if (R->n == R->max) { R->ok = false; return; }
    R->r[R->n++] = len;
}

/* One cycle (PARIS timing, unit blocks a dit): the text, a word gap, the long carrier (carrier blocks; 0 none), a word gap.
 * Returns the number of runs; 0 when they do not fit or no key-down is in them. */
static uint32_t cw_runs(int32_t *runs, uint32_t max, const char *text, int32_t unit, int32_t carrier) {
    runs_t R = {runs, 0, max, true};
    int32_t gap = 0;                                           /* units of key up owed before the next element */
    for (const char *p = text; *p; ++p) {
        if (*p == ' ') { if (R.n) gap = 7; continue; }
        const char *c = cw_code(*p);
        if (!c) continue;
        for (; *c; ++c) {
            run_add(&R, -gap * unit);
            run_add(&R, (*c == '-' ? 3 : 1) * unit);
            gap = 1;
        }
        gap = 3;
    }
    if (carrier > 0) {
        if (R.n) run_add(&R, -7 * unit);
        run_add(&R, carrier);
    }
    run_add(&R, -7 * unit);
    if (!R.ok) return 0;
    for (uint32_t k = 0; k < R.n; ++k)
        if (runs[k] > 0) return R.n;
    return 0;
}

typedef struct {
    const int32_t *runs, *ramp;          /* ramp: amplitude in Q8 DAC codes for envelope steps 0 .. R */
    const int16_t *ci, *cq;              /* NCO tables, Q13 */
    int32_t di[CW_BLOCK], dq[CW_BLOCK];  /* DC correction per sample of a block */
    uint32_t nruns, R, inc, base;
    bool once;
    uint32_t late, blocks;
} cw_ctx_t;

/* Returns 3 for a byte from the host, 6 at the end of the runs (once). Per block, the jobs have samples of their own: the keying
 * at 3, the envelope step at 7, the end / USB check at 11. */
static int __attribute__((noinline)) IRAM_ATTR cw_loop(cw_ctx_t *c) {
    const int16_t *const ci = c->ci, *const cq = c->cq;
    const int32_t *const ramp = c->ramp, *const runs = c->runs;
    const uint32_t inc = c->inc, R = c->R, base = c->base, period = CPU_HZ / CW_FS;
    uint32_t r = 0, left = (uint32_t)(runs[0] > 0 ? runs[0] : -runs[0]), e = 0, phase = 0, late = 0, blocks = 0, chk = CW_CHECK;
    bool key = runs[0] > 0, done = false;
    int32_t a = 0;
    int why = 3;
    uint32_t word = base | iq10(c->di[0], c->dq[0]);
    const unsigned irq = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t tn = esp_cpu_get_cycle_count() + 20000u;
    for (;;) {
        for (uint32_t j = 0; j < CW_BLOCK; ++j) {
            uint32_t now;
            while ((int32_t)((now = esp_cpu_get_cycle_count()) - tn) < 0) {}
            REG_WRITE(TXDC_REG, word);
            late += now - tn > 8u;
            tn += period;
            if (j == 3u) {
                if (!--left) {
                    if (++r == c->nruns && c->once) {          /* the end, key up: wait for the envelope */
                        done = true;
                        key = false;
                        left = UINT32_MAX;
                    } else {
                        if (r == c->nruns) r = 0;
                        key = runs[r] > 0;
                        left = (uint32_t)(key ? runs[r] : -runs[r]);
                    }
                }
            } else if (j == 7u) {
                if (key) { if (e < R) ++e; }
                else if (e) --e;
                a = ramp[e];
            } else if (j == 11u) {
                if (done && !e) { why = 6; goto out; }
                if (!--chk) {
                    chk = CW_CHECK;
                    if (usb_serial_jtag_ll_rxfifo_data_available()) goto out;
                }
            }
            phase += inc;
            const uint32_t k = phase >> (32u - CW_SIN_BITS);
            const int32_t i = ((a * ci[k] + (1 << 20)) >> 21) + c->di[(j + 1u) & (CW_BLOCK - 1u)];
            const int32_t q = ((a * cq[k] + (1 << 20)) >> 21) + c->dq[(j + 1u) & (CW_BLOCK - 1u)];
            word = base | ((uint32_t)i & 0x3ffu) | (((uint32_t)q & 0x3ffu) << 10);
        }
        ++blocks;
    }
out:
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    c->late = late;
    c->blocks = blocks;
    return why;
}

static int16_t *sin_tables(uint32_t n) {        /* cos then sin, Q13, n entries each */
    int16_t *t = malloc(2u * n * sizeof(int16_t));
    if (!t) return NULL;
    for (uint32_t k = 0; k < n; ++k) {
        const float x = 2.0f * (float)M_PI * (float)k / (float)n;
        t[k] = (int16_t)lroundf(8192.0f * cosf(x));
        t[n + k] = (int16_t)lroundf(8192.0f * sinf(x));
    }
    return t;
}

/* Transmits cfg's text (and long carrier), repeated, or once. Returns 3: a byte from the host, 6: sent once, 0: could not start. */
static int cw_start(const cw_cfg_t *cfg, bool once) {
    const uint32_t lo_khz = cw_lo_khz(cfg);
    if (!lo_khz) { say("ERR CW frequency: carrier and LO within %lu..%lu MHz\r\n", (unsigned long)(FMIN_KHZ / 1000), (unsigned long)(FMAX_KHZ / 1000)); return 0; }
    float dci, dcq;
    const char *src;
    dc_for(lo_khz, &dci, &dcq, &src);
    if (cfg->amp + fmaxf(fabsf(dci), fabsf(dcq)) > 510.0f) { say("ERR CW AMP + DC over 510\r\n"); return 0; }
    const uint32_t unit = (uint32_t)lroundf(1.2f / cfg->wpm * CW_FS / CW_BLOCK);
    uint32_t R = (uint32_t)lroundf(cfg->rise_100us * 1e-4f * CW_FS / CW_BLOCK);
    if (R > unit / 2u) R = unit / 2u;                          /* a dit keeps a flat top */
    if (R < 1u) R = 1u;
    int32_t *runs = malloc(CW_RUNS_MAX * sizeof(int32_t)), *ramp = malloc((R + 1u) * sizeof(int32_t));
    int16_t *tabs = sin_tables(CW_SIN_N);
    cw_ctx_t c = {.runs = runs, .ramp = ramp, .R = R, .once = once};
    if (runs && ramp && tabs)
        c.nruns = cw_runs(runs, CW_RUNS_MAX, cfg->text, (int32_t)unit, (int32_t)((uint64_t)cfg->carrier_s * CW_FS / CW_BLOCK));
    if (!runs || !ramp || !tabs || !c.nruns) {
        say(!runs || !ramp || !tabs ? "ERR CW no memory\r\n" : "ERR CW nothing to send\r\n");
        free(runs); free(ramp); free(tabs);
        return 0;
    }
    for (uint32_t k = 0; k <= R; ++k)                          /* raised cosine: the 50 % points keep the element's length */
        ramp[k] = (int32_t)lroundf(cfg->amp * 256.0f * 0.5f * (1.0f - cosf((float)M_PI * (float)k / (float)R)));
    c.ci = tabs;
    c.cq = tabs + CW_SIN_N;
    dc_pattern(c.di, dci);
    dc_pattern(c.dq, dcq);
    const double nco = (double)cfg->fhz - lo_khz * 1000.0;     /* the PLL takes whole kHz (step to be checked on the C5) */
    c.inc = (uint32_t)(int32_t)llround(nco / CW_FS * 4294967296.0);
    tx_chain_on(lo_khz);
    c.base = dac_base();
    say("OK CW LO %.0f NCO %.3f F %.3f AMP %u WPM %u UNIT %lu blocks RISE %lu blocks DC %.2f %.2f (%s) RUNS %lu PA %u FS %lu\r\n",
        lo_khz * 1000.0, (double)(int32_t)c.inc * CW_FS / 4294967296.0, lo_khz * 1000.0 + (double)(int32_t)c.inc * CW_FS / 4294967296.0,
        (unsigned)cfg->amp, (unsigned)cfg->wpm, (unsigned long)unit, (unsigned long)R, (double)dci, (double)dcq, src,
        (unsigned long)c.nruns, (unsigned)cfg->pa, (unsigned long)CW_FS);
    const int why = cw_loop(&c);
    tx_off();
    free(tabs);
    free(ramp);
    free(runs);
    if (why == 6) say("CW SENT late %lu of %lu samples\r\n", (unsigned long)c.late, (unsigned long)(c.blocks * CW_BLOCK));
    else say("%s host late %lu of %lu samples\r\n", once ? "CW SEND STOPPED" : "CW END", (unsigned long)c.late,
             (unsigned long)(c.blocks * CW_BLOCK));
    return why;
}

static void cw_send(const char *text) {
    cw_cfg_t c = cw_cfg;
    const size_t n = strlen(text);
    if (!n || n > CW_TEXT_MAX) { say("ERR CW SEND: 1..%u characters\r\n", CW_TEXT_MAX); return; }
    memset(c.text, 0, sizeof(c.text));
    for (size_t i = 0; i < n; ++i) {
        const char ch = (text[i] >= 'a' && text[i] <= 'z') ? (char)(text[i] - 'a' + 'A') : text[i];
        if (ch != ' ' && !cw_code(ch)) { say("ERR CW SEND: no Morse code for '%c'\r\n", ch); return; }
        c.text[i] = ch;
    }
    c.carrier_s = 0;
    say("CW SEND %s\r\n", c.text);
    cw_start(&c, true);
}

static void cw_keep(void) {             /* a beacon command: the beacon keeps (or starts) running */
    if (cw_on) {
        host_hold = false;
        air_restart = true;
    }
}

static void cw_command(const char *arg) {
    while (*arg == ' ') ++arg;
    if (!*arg || !strcmp(arg, "INFO")) {
        cw_say();
        cw_keep();
        return;
    }
    if (!strncmp(arg, "SEND ", 5)) {
        cw_send(arg + 5);
        cw_keep();
        return;
    }
    if (!strcmp(arg, "ON")) {
        if (!cw_lo_khz(&cw_cfg)) { say("ERR CW frequency: carrier and LO within %lu..%lu MHz\r\n", (unsigned long)(FMIN_KHZ / 1000), (unsigned long)(FMAX_KHZ / 1000)); return; }
        cw_on = true;
        dc_test = false;
    } else if (!strcmp(arg, "OFF")) {
        cw_on = false;
        cw_say();
        return;
    } else if (!strcmp(arg, "SAVE")) {
        if (!cw_save()) say("ERR CW SAVE\r\n");
    } else if (!strcmp(arg, "DEFAULTS")) {
        cw_cfg = cw_defaults;
    } else if (!strncmp(arg, "SET ", 4)) {
        const char *k = arg + 4;
        while (*k == ' ') ++k;
        const char *v = strchr(k, ' ');
        if (!v) { say("ERR CW SET key value\r\n"); return; }
        const size_t klen = (size_t)(v - k);
        while (*v == ' ') ++v;
        cw_cfg_t c = cw_cfg;
        char *e;
        const double x = strtod(v, &e);
        bool ok = e != v && !*e;
#define CW_KEY(s) (klen == sizeof(s) - 1 && !strncmp(k, s, klen))
        if (CW_KEY("F")) { ok = ok && x >= FMIN_KHZ / 1e3 && x <= FMAX_KHZ / 1e3; c.fhz = ok ? (uint64_t)llround(x * 1e6) : c.fhz; }
        else if (CW_KEY("NCO")) { ok = ok && fabs(x) <= 900e3; c.nco_hz = ok ? (int32_t)lround(x) : c.nco_hz; }
        else if (CW_KEY("AMP")) { ok = ok && x >= 1 && x <= 480; c.amp = ok ? (uint16_t)x : c.amp; }
        else if (CW_KEY("WPM")) { ok = ok && x >= 5 && x <= 60; c.wpm = ok ? (uint8_t)x : c.wpm; }
        else if (CW_KEY("CARRIER")) { ok = ok && x >= 0 && x <= 600; c.carrier_s = ok ? (uint16_t)x : c.carrier_s; }
        else if (CW_KEY("RISE")) { ok = ok && x >= 0.5 && x <= 20; c.rise_100us = ok ? (uint16_t)lround(x * 10) : c.rise_100us; }
        else if (CW_KEY("PA")) { ok = ok && (x == 0 || x == 1); c.pa = ok ? (uint8_t)x : c.pa; }
        else if (CW_KEY("AUTO")) { ok = ok && (x == 0 || x == 1); c.autostart = ok ? (uint8_t)x : c.autostart; }
        else if (CW_KEY("TEXT")) {
            ok = strlen(v) <= CW_TEXT_MAX;
            if (ok) {
                memset(c.text, 0, sizeof(c.text));
                for (size_t i = 0; v[i]; ++i) c.text[i] = (v[i] >= 'a' && v[i] <= 'z') ? (char)(v[i] - 'a' + 'A') : v[i];
            }
        } else {
            say("ERR CW SET F|NCO|AMP|WPM|TEXT|CARRIER|RISE|PA|AUTO value\r\n");
            return;
        }
#undef CW_KEY
        if (!ok) {
            say("ERR CW SET %.*s: F %lu..%lu MHz, NCO +-9e5 Hz, AMP 1..480, WPM 5..60, TEXT <= %u, CARRIER 0..600 s, RISE 0.5..20 ms, "
                "PA / AUTO 0|1\r\n", (int)klen, k, (unsigned long)(FMIN_KHZ / 1000), (unsigned long)(FMAX_KHZ / 1000), CW_TEXT_MAX);
            return;
        }
        if (cw_on && !cw_lo_khz(&c)) { say("ERR CW frequency: carrier and LO within %lu..%lu MHz\r\n", (unsigned long)(FMIN_KHZ / 1000), (unsigned long)(FMAX_KHZ / 1000)); return; }
        cw_cfg = c;
    } else {
        say("ERR CW [INFO] | ON | OFF | SET key value | SAVE | DEFAULTS | SEND text\r\n");
        return;
    }
    cw_say();
    cw_keep();
}

/* ------------------------------------------------------------ SSB from the host */
#define SSB_FS 1600000u                 /* DAC samples per second: 150 CPU cycles a sample */
#define SSB_INTERP 32u                  /* DAC samples per input pair */
#define SSB_IN_RATE (SSB_FS / SSB_INTERP)   /* 50000 pairs per second, as the C3 */
#define SSB_RING 32768u                 /* bytes: 8192 pairs = 164 ms */
#define SSB_SILENCE_US 500000u
#define SSB_REPORT_PAIRS 128u           /* pairs between fill reports (2.6 ms) */
#define SSB_SIN_BITS 11u
#define SSB_SIN_N (1u << SSB_SIN_BITS)
_Static_assert(CPU_HZ % SSB_FS == 0, "SSB_FS must divide the CPU clock");

typedef struct {
    uint8_t *ring;
    const int16_t *tc, *ts;              /* cos, sin Q13 */
    int32_t di[16], dq[16];
    uint32_t inc, amp, base;
    uint32_t qw, qr, under, late, pairs;
} ssb_ctx_t;

/* One input pair per SSB_INTERP samples; u, v step linearly to the next pair (DAC codes x 2^15). Every job has a sample of its
 * own so that no sample is much later than the others: a USB byte may be read at every odd sample (16 a pair, 4 needed; every 4th
 * as on the C3 left the C5 short of data, 2026-12-08: its USB registers are slower), the silence
 * check at 2, the next pair from the ring at 6, its steps at 14 (from where u, v end this pair), the fill report a byte at a time
 * from 20 to 30. */
static void __attribute__((noinline)) IRAM_ATTR ssb_loop(ssb_ctx_t *c) {
    const int16_t *const tc = c->tc, *const ts = c->ts;
    uint8_t *const ring = c->ring;
    const uint32_t inc = c->inc, amp = c->amp, base = c->base, period = CPU_HZ / SSB_FS, m = SSB_RING - 1u;
    uint32_t qw = 0, qr = 0, under = 0, late = 0, cycles = 0, pairs = 0, phase = 0, qw_seen = 0, rep = 0;
    bool reporting = false;
    int32_t u = 0, v = 0, du = 0, dv = 0, ndu = 0, ndv = 0, ti = 0, tq = 0;
    uint32_t word = base | iq10(c->di[0], c->dq[0]);
    const unsigned irq = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t tn = esp_cpu_get_cycle_count() + 20000u, t_rx = tn, limit = 3u * CPU_HZ;   /* 3 s before the first byte */
    for (;;) {
        for (uint32_t j = 0; j < SSB_INTERP; ++j) {
            uint32_t now;
            while ((int32_t)((now = esp_cpu_get_cycle_count()) - tn) < 0) {}
            REG_WRITE(TXDC_REG, word);
            late += now - tn > 8u;
            tn += period;
            if (j == 0) { du = ndu; dv = ndv; }
            u += du;
            v += dv;
            phase += inc;
            if (j & 1u) {
                if (qw - qr < m && USB_SERIAL_JTAG.ep1_conf.serial_out_ep_data_avail) ring[qw++ & m] = (uint8_t)USB_SERIAL_JTAG.ep1.val;
            } else if (j == 2u) {
                if (!(cycles & 63u)) {                         /* silence: the host's PTT is off */
                    const uint32_t t = esp_cpu_get_cycle_count();
                    if (qw != qw_seen) { qw_seen = qw; t_rx = t; limit = SSB_SILENCE_US * (CPU_HZ / 1000000u); }
                    else if (t - t_rx > limit) goto out;
                }
            } else if (j == 6u) {                              /* the next pair */
                if (qw - qr >= 4u) {
                    ti = (int16_t)(ring[qr & m] | ring[(qr + 1u) & m] << 8);
                    tq = (int16_t)(ring[(qr + 2u) & m] | ring[(qr + 3u) & m] << 8);
                    qr += 4u;
                    ++pairs;
                } else {
                    ti = tq = 0;
                    under += qw != 0;
                }
            } else if (j == 14u) {                             /* its steps, from where u, v end this pair */
                ndu = (ti * (int32_t)amp - (u + du * (int32_t)(SSB_INTERP - 1u - j))) / (int32_t)SSB_INTERP;
                ndv = (tq * (int32_t)amp - (v + dv * (int32_t)(SSB_INTERP - 1u - j))) / (int32_t)SSB_INTERP;
            } else if (j == 20u) {
                reporting = !(cycles & (SSB_REPORT_PAIRS - 1u)) && USB_SERIAL_JTAG.ep1_conf.serial_in_ep_data_free;
                if (reporting) {
                    const uint32_t fill = (qw - qr) / 4u;
                    rep = 0xB7u | (fill & 0xFFFFu) << 8 | (under > 255u ? 255u : under) << 24;
                }
            } else if (j == 22u || j == 24u || j == 26u || j == 28u) {
                if (reporting) { USB_SERIAL_JTAG.ep1.val = rep & 255u; rep >>= 8; }   /* the whole register */
            } else if (j == 30u) {
                if (reporting) usb_serial_jtag_ll_txfifo_flush();
            }
            const uint32_t k = phase >> (32u - SSB_SIN_BITS);
            const int32_t uu = u >> 11, vv = v >> 11;          /* codes x 16 */
            const int32_t i = ((uu * tc[k] - vv * ts[k] + (1 << 16)) >> 17) + c->di[(j + 1u) & 15u];
            const int32_t q = ((uu * ts[k] + vv * tc[k] + (1 << 16)) >> 17) + c->dq[(j + 1u) & 15u];
            word = base | ((uint32_t)i & 0x3ffu) | (((uint32_t)q & 0x3ffu) << 10);
        }
        ++cycles;
    }
out:
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    c->qw = qw; c->qr = qr; c->under = under; c->late = late; c->pairs = pairs;
}

/* SSB ON: the CW settings' F, NCO, AMP; the stream follows the OK line at once. */
static void ssb_run(void) {
    const cw_cfg_t cfg = cw_cfg;
    const uint32_t lo_khz = cw_lo_khz(&cfg);
    if (!lo_khz) { say("ERR SSB frequency: carrier and LO within %lu..%lu MHz\r\n", (unsigned long)(FMIN_KHZ / 1000), (unsigned long)(FMAX_KHZ / 1000)); return; }
    float dci, dcq;
    const char *src;
    dc_for(lo_khz, &dci, &dcq, &src);
    if (cfg.amp + fmaxf(fabsf(dci), fabsf(dcq)) > 510.0f) { say("ERR SSB AMP + DC over 510\r\n"); return; }
    uint8_t *ring = malloc(SSB_RING);
    int16_t *tabs = sin_tables(SSB_SIN_N);
    if (!ring || !tabs) { free(ring); free(tabs); say("ERR SSB no memory\r\n"); return; }
    ssb_ctx_t c = {.ring = ring, .tc = tabs, .ts = tabs + SSB_SIN_N, .amp = cfg.amp};
    dc_pattern(c.di, dci);
    dc_pattern(c.dq, dcq);
    const double nco = (double)cfg.fhz - lo_khz * 1000.0;
    c.inc = (uint32_t)(int32_t)llround(nco / SSB_FS * 4294967296.0);
    tx_chain_on(lo_khz);
    c.base = dac_base();
    usb_drain();
    say("OK SSB LO %.0f NCO %.3f F %.3f AMP %u RATE %u RING %u DC %.2f %.2f (%s) PA %u\r\n", lo_khz * 1000.0,
        (double)(int32_t)c.inc * SSB_FS / 4294967296.0, lo_khz * 1000.0 + (double)(int32_t)c.inc * SSB_FS / 4294967296.0,
        (unsigned)cfg.amp, (unsigned)SSB_IN_RATE, (unsigned)(SSB_RING / 4u), (double)dci, (double)dcq, src, (unsigned)cfg.pa);
    ssb_loop(&c);
    tx_off();
    free(tabs);
    free(ring);
    vTaskDelay(pdMS_TO_TICKS(30));
    usb_drain();
    say("SSB END pairs %lu underruns %lu late %lu\r\n", (unsigned long)c.pairs, (unsigned long)c.under, (unsigned long)c.late);
}

/* ------------------------------------------------------------ BDC */

static void dc_test_words(float dci, float dcq) {
    int32_t di[16], dq[16];
    dc_pattern(di, dci);
    dc_pattern(dq, dcq);
    for (uint32_t j = 0; j < 16u; ++j) dc_w[j] = iq10(di[j], dq[j]);
}

/* A line read while BDC TEST transmits: "BDC i q", "BDC" and "BDC GET" are answered here (a new correction only rewrites the words:
 * starting the transmitter again calibrates it afresh, which moves the leakage by tenths of a code). Any other line goes to
 * dc_pending for the main loop. Returns true to go on transmitting. */
static bool dc_test_line(void) {
    char line[sizeof(dc_pending)];
    size_t n = 0;
    const int64_t t0 = esp_timer_get_time();
    for (;;) {
        uint8_t ch;
        if (usb_serial_jtag_ll_read_rxfifo(&ch, 1)) {
            if (ch == '\r') continue;
            if (ch == '\n') break;
            if (n < sizeof(line) - 1) line[n++] = (char)ch;
        } else if (esp_timer_get_time() - t0 > 100000) {       /* no end of line within 0.1 s */
            break;
        }
    }
    line[n] = 0;
    if (!n) return true;
    const char *arg = line + 3;
    while (*arg == ' ') ++arg;
    if (!strncmp(line, "BDC", 3) && (line[3] == 0 || line[3] == ' ')) {
        char *e1, *e2;
        const float i = strtof(arg, &e1), q = strtof(e1, &e2);
        if (!*arg || !strcmp(arg, "GET")) {
            dc_test_until = esp_timer_get_time() + DCT_TEST_US;
            dc_say(dc_fkhz());
            return true;
        }
        if (e1 != arg && e2 != e1 && !*e2 && dc_ok(i, q)) {
            dc_hand[0] = i;
            dc_hand[1] = q;
            dc_by_hand = true;
            dc_test_words(i, q);
            dc_test_until = esp_timer_get_time() + DCT_TEST_US;
            dc_say(dc_fkhz());
            return true;
        }
    }
    strcpy(dc_pending, line);
    return false;
}

/* Returns 3: a line for the main loop (in dc_pending) or bytes that were no line, 5: DCT_TEST_US without a BDC command. */
static int dc_test_run(void) {
    float i, q;
    const char *src;
    const uint32_t f = dc_fkhz();
    dc_for(f, &i, &q, &src);
    dc_test_words(i, q);
    tx_chain_on(f);
    say("BDC TEST %.3f MHz dc %.3f %.3f (%s): the leakage alone\r\n", f / 1000.0, (double)i, (double)q, src);
    const uint32_t step = CPU_HZ / DC_RATE, base = dac_base();
    int why = 5;
    for (;;) {
        const int64_t left = dc_test_until - esp_timer_get_time();
        if (left <= 0) break;
        const uint64_t periods = (uint64_t)left * (DC_RATE / 16u) / 1000000u + 1u;
        words_run(dc_w, 16, step, base, (uint32_t)periods);
        if (!usb_serial_jtag_ll_rxfifo_data_available()) continue;   /* the time is up (checked above) */
        if (!dc_test_line()) {
            why = 3;
            break;
        }
    }
    tx_off();
    if (why == 5) {
        dc_test = false;
        say("BDC TEST timeout: TX off\r\n");
    }
    return why;
}

static void bdc_keep(void) {
    host_hold = false;
    air_restart = true;
}

static void bdc(const char *arg) {
    while (*arg == ' ') ++arg;
    const unsigned long fmin = FMIN_KHZ / 1000, fmax = FMAX_KHZ / 1000;
    if (dc_test) dc_test_until = esp_timer_get_time() + DCT_TEST_US;   /* every BDC command keeps the test alive */
    if (!strncmp(arg, "GET", 3) && (arg[3] == 0 || arg[3] == ' ')) {
        const char *f = arg + 3;
        while (*f == ' ') ++f;
        char *e;
        const double mhz = *f ? strtod(f, &e) : 0.0;
        if (*f && (e == f || *e || mhz < fmin || mhz > fmax)) { say("ERR BDC GET [f_MHz %lu..%lu]\r\n", fmin, fmax); return; }
        dc_say(*f ? (uint32_t)llround(mhz * 1000.0) : dc_fkhz());
        bdc_keep();
        return;
    }
    if (!strcmp(arg, "LIST")) {
        say("BDCT %lu\r\n", (unsigned long)dct_n);
        for (uint32_t k = 0; k < dct_n; ++k) say("BDCT %lu %.3f %.3f\r\n", (unsigned long)dct[k].fkhz, (double)dct[k].i, (double)dct[k].q);
        bdc_keep();
        return;
    }
    if (!strncmp(arg, "TEST", 4) && (arg[4] == 0 || arg[4] == ' ')) {
        const char *t = arg + 4;
        while (*t == ' ') ++t;
        if (!strcmp(t, "off")) {
            dc_test = false;
        } else if (!strncmp(t, "on", 2) && (t[2] == 0 || t[2] == ' ')) {
            const char *f = t + 2;
            while (*f == ' ') ++f;
            char *e;
            const double mhz = *f ? strtod(f, &e) : 0.0;
            if (*f && (e == f || *e || mhz < fmin || mhz > fmax)) { say("ERR BDC TEST on [f_MHz %lu..%lu] | off\r\n", fmin, fmax); return; }
            dc_test = true;
            cw_on = false;
            dc_test_fkhz = *f ? (uint32_t)llround(mhz * 1000.0) : 0;
            dc_test_until = esp_timer_get_time() + DCT_TEST_US;
        } else {
            say("ERR BDC TEST on [f_MHz] | off\r\n");
            return;
        }
    } else if (!strncmp(arg, "PUT ", 4)) {
        char *e0, *e1, *e2;
        const double mhz = strtod(arg + 4, &e0);
        const float i = strtof(e0, &e1), q = strtof(e1, &e2);
        if (e0 == arg + 4 || e1 == e0 || e2 == e1 || *e2 || mhz < fmin || mhz > fmax || !dc_ok(i, q)) { say("ERR BDC PUT f_MHz i q\r\n"); return; }
        const uint32_t f = (uint32_t)llround(mhz * 1000.0);
        if (!dct_put(f, i, q)) say("ERR BDC PUT%s\r\n", dct_n == DCT_MAX ? " (table full: BDC RESET)" : "");
        dc_say(f);
        bdc_keep();
        return;
    } else if (!strcmp(arg, "SAVE")) {
        float i, q;
        const char *src;
        const uint32_t f = dc_fkhz();
        dc_for(f, &i, &q, &src);
        if (dct_put(f, i, q)) dc_by_hand = false;
        else say("ERR BDC SAVE%s\r\n", dct_n == DCT_MAX ? " (table full: BDC RESET)" : "");
    } else if (!strcmp(arg, "RESET")) {
        dct_n = 0;
        dc_by_hand = false;
        if (!dct_store()) say("ERR BDC RESET\r\n");
    } else if (*arg) {
        char *e1, *e2;
        const float i = strtof(arg, &e1), q = strtof(e1, &e2);
        if (e1 == arg || e2 == e1 || *e2 || !dc_ok(i, q)) {
            say("ERR BDC i q (DAC codes, -512..512) | GET [f_MHz] | SAVE | PUT f_MHz i q | LIST | RESET | TEST on [f_MHz] | off\r\n");
            return;
        }
        dc_hand[0] = i;
        dc_hand[1] = q;
        dc_by_hand = true;
    }
    dc_say(dc_fkhz());
    bdc_keep();
}

/* ------------------------------------------------------------ TONE (bench) */
#define TONE_RATE 2000000u
#define TONE_MAX 4000u                  /* samples per period: tones down to 0.5 kHz */

static void tone(int32_t khz, int32_t amp) {
    const uint32_t lo_khz = cw_lo_khz(&cw_cfg);
    const uint32_t n = khz ? (uint32_t)lroundf((float)TONE_RATE / (1000.0f * fabsf((float)khz))) : 0;
    if (!lo_khz || n < 4 || n > TONE_MAX || amp < 1 || amp > 511) { say("ERR TONE kHz (0.5-500 either side of the CW LO) [amp 1-511]\r\n"); return; }
    uint32_t *w = malloc(n * sizeof(uint32_t));
    if (!w) { say("ERR no memory\r\n"); return; }
    const float ph = (khz > 0 ? 2.0f : -2.0f) * (float)M_PI / (float)n;
    for (uint32_t k = 0; k < n; ++k) w[k] = iq10(lroundf(amp * cosf(ph * k)), lroundf(amp * sinf(ph * k)));
    tx_chain_on(lo_khz);
    say("TONE LO %.3f MHz %+.3f kHz amp %ld scale %lu: any key stops\r\n", lo_khz / 1000.0,
        (khz > 0 ? 1.0 : -1.0) * TONE_RATE / 1000.0 / n, (long)amp, (unsigned long)scale);
    const uint32_t late = words_run(w, n, CPU_HZ / TONE_RATE, dac_base(), 0);
    free(w);
    usb_drain();
    tx_off();
    say("TONE off, worst lateness %lu cycles\r\n", (unsigned long)late);
}

/* ------------------------------------------------------------ interface */

void tx_init(void) {
    txdc_boot = txdc_orig = REG_READ(TXDC_REG) & ~TXDC_IQ;
    dc_load();
    cw_load();
}

bool tx_wants_air(void) { return dc_test || cw_on; }

int tx_air_run(void) {
    dc_pending[0] = 0;
    return dc_test ? dc_test_run() : cw_start(&cw_cfg, false);
}

const char *tx_pending_line(void) { return dc_pending; }

void tx_state(void) {
    say("ST TX %s CW ON %u F %.3f NCO %ld AMP %u SCALE %lu BDC %lu entries%s TEST %u\r\n", tx_on ? "on" : "off", (unsigned)cw_on,
        cw_cfg.fhz / 1e3, (long)cw_cfg.nco_hz, (unsigned)cw_cfg.amp, (unsigned long)scale, (unsigned long)dct_n,
        dc_by_hand ? " (by hand)" : "", (unsigned)dc_test);
}

static bool word_is(const char *line, const char *w) {
    const size_t n = strlen(w);
    return !strncmp(line, w, n) && (line[n] == 0 || line[n] == ' ');
}

bool tx_command(char *line) {
    if (word_is(line, "CW")) { cw_command(line + 2); return true; }
    if (word_is(line, "BDC")) { bdc(line + 3); return true; }
    if (!strcmp(line, "SSB ON")) { ssb_run(); return true; }
    if (word_is(line, "TONE")) {
        char *e;
        const long khz = strtol(line + 4, &e, 10);
        const long amp = *e ? strtol(e, NULL, 10) : 200;
        tone((int32_t)khz, (int32_t)amp);
        return true;
    }
    if (word_is(line, "SCALE")) {
        const char *a = line + 5;
        while (*a == ' ') ++a;
        if (*a) {
            const int s = atoi(a);
            if (s < 0 || s > 255) { say("ERR SCALE 0-255\r\n"); return true; }
            scale = (uint32_t)s;
            if (tx_on) set_scale();
        }
        say("OK SCALE %lu\r\n", (unsigned long)scale);
        return true;
    }
    if (!strcmp(line, "PA 0")) { say("OK PA 0 GPIO none\r\n"); return true; }      /* the page switches the C3's PA off */
    if (word_is(line, "PA")) { say("ERR PA: no PA output on this board\r\n"); return true; }
    if (!strcmp(line, "OFF")) { cw_on = dc_test = false; tx_off(); say("OK OFF\r\n"); return true; }
    return false;
}
