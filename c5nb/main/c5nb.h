/* ESP32-C5 NB transceiver (c5nb): what main.c, tx.c and rx.c share. GPL-3.0-or-later. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CPU_HZ 240000000u
#define FMIN_KHZ 2300000u                /* the C5 tunes both bands (5 GHz path from 4500 MHz) */
#define FMAX_KHZ 5900000u

#ifndef C5NB_ANT_GPIO
#define C5NB_ANT_GPIO 26                 /* Waveshare ESP32-C5-Zero RF switch: 1 = U.FL; -1: none */
#endif

/* PHY of the ESP32-C5 (libphy, librftest), as ESP32-ATV tx/c5cw and rx/c5rx use them */
extern void esp_phy_wifi_tx_tone(uint32_t start, uint32_t mhz, uint32_t backoff);
extern void phy_stop_tx_tone(unsigned en);
extern void phy_set_rf_freq_offset(unsigned xtal, unsigned mhz, int khz);
extern void phy_set_chanfreq(unsigned mhz, unsigned mode);
extern void phy_pbus_workmode(void);
extern void phy_pbus_xpd_tx_off(void);
extern void phy_pbus_xpd_rx_on(unsigned en);
extern void phy_set_rxclk_en(unsigned en);
extern void force_rx_gain(unsigned force, unsigned index, unsigned bt);
extern unsigned char phy_param[];
#define PHY_PARAM_XTAL 49

/* main.c */
void usb_write(const void *data, size_t n);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void usb_drain(void);                    /* throws away what the host sent */
void ant_set(void);                      /* the RF switch to U.FL (the vendor CW puts it back to the chip antenna) */
extern bool host_hold;                   /* a command came that is no beacon command: the CW beacon / BDC TEST stay off */
extern bool air_restart;                 /* the command wants the beacon (BDC TEST) on the air now */

/* tx.c */
void tx_init(void);                      /* after the PHY's start: TXDC's boot value, NVS (BDC table, CW settings) */
bool tx_command(char *line);             /* CW, SSB, BDC, TONE, SCALE, PA, TX; false: not ours */
bool tx_wants_air(void);                 /* the CW beacon is on, or BDC TEST */
int tx_air_run(void);                    /* runs it until a byte from the host (3), or 5: BDC TEST forgotten, 0: could not */
const char *tx_pending_line(void);       /* a line BDC TEST read while it transmitted ("" none) */
void tx_state(void);

/* rx.c */
void rx_init(void);
bool rx_command(char *line);             /* FREQ, FOFS, GAIN, IQS, RAW, G; false: not ours */
void rx_radio_lost(void);                /* the transmitter had the radio: set it up again before the next run */
void rx_state(void);
