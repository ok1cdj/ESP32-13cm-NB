/* ESP32-C5 NB transceiver for 13 cm and 6 cm on one board (c5nb): narrowband CW / SSB transmit and a continuous IQ stream for
 * receive, one radio, half duplex, ruled by the NB TRX web page (web/) over the C5's native USB.
 *
 * The C5's radio path is the one ESP32-ATV (github.com/ok1cdj/ESP32-ATV, GPL-3) found for DATV, after
 * fedaykinofdune/esp32-C5-sdr-tx (GPL-3): tx/c5cw (the TX DC register as a DAC) and rx/c5rx (the IQ estimator's running sums).
 * Here the commands are those of the NB TRX's two boards, so that the page drives the C5 as it drives them:
 *   transmit (tx.c) as the ESP32-C3 (fw/ESP32-DATV-SA, cw-beacon): CW [INFO|ON|OFF|SET k v|SAVE|DEFAULTS|SEND text], SSB ON (int16
 *     I/Q pairs at 50 kS/s, B7 fill reports), BDC ..., PA 0; and TONE kHz [amp], SCALE n for the bench
 *   receive (rx.c) as ESP-SDR's IQS stream on the ESP32-S3 (fw/esp-sdr/docs/iq-stream.md): FREQ, FOFS, GAIN, IQS ...
 *   common: INFO, CAPS (the page's probe), ST, ANT 1|0, LED n, HEAP
 * The 48 MHz reference (a TCXO for NB) is picked by the chip at boot (IDF has only XTAL_FREQ_AUTO for the C5); INFO reports it.
 * As on the C3, a CW beacon that is on (CW ON, or CW SET AUTO 1 at power-up) transmits while the host is quiet: a byte stops it,
 * it starts again BEACON_IDLE_US after the last command unless a command that is no CW / BDC command came.
 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c5_led.h"
#include "c5nb.h"
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_clk_tree.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "nvs_flash.h"
#include "soc/soc.h"

#define TXDC_REG 0x600a0c08u
#define TXDC_IQ 0x000fffffu
#define BEACON_IDLE_US 5000000

bool host_hold;
bool air_restart;
uint32_t led_level = 12u;
static uint32_t ant = 1;

/* ------------------------------------------------------------ USB */

void usb_write(const void *data, size_t n) {
    const uint8_t *p = data;
    int64_t deadline = esp_timer_get_time() + 500000;
    while (n) {
        if (usb_serial_jtag_ll_txfifo_writable()) {
            const int w = usb_serial_jtag_ll_write_txfifo(p, n > 64 ? 64 : n);
            usb_serial_jtag_ll_txfifo_flush();
            p += w;
            n -= w;
            deadline = esp_timer_get_time() + 500000;
        } else if (esp_timer_get_time() > deadline) {
            return;                  /* nobody reads */
        }
    }
}

void say(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n > 0) usb_write(b, n < (int)sizeof(b) ? (size_t)n : sizeof(b) - 1);
}

void usb_drain(void) {
    uint8_t c;
    while (usb_serial_jtag_ll_read_rxfifo(&c, 1)) {}
}

void ant_set(void) {
    if (C5NB_ANT_GPIO >= 0) gpio_set_level(C5NB_ANT_GPIO, ant);
}

/* ------------------------------------------------------------ commands */

static uint32_t xtal_mhz(void) {
    uint32_t hz = 0;
    esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_XTAL, ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT, &hz);
    return hz / 1000000u;
}

static void info(void) {
    say("C5NB 1 FW %s XTAL %lu MHz BANDS 2300-5900 MHz\r\n", esp_app_get_description()->version, (unsigned long)xtal_mhz());
}

static void state(void) {
    tx_state();
    rx_state();
}

static void handle(char *line) {
    const bool hold = host_hold;
    host_hold = true;                                /* a command: the beacon stays off, unless a CW / BDC command keeps it */
    if (tx_command(line) || rx_command(line)) return;
    char *cmd = strtok(line, " "), *a1 = strtok(NULL, " ");
    if (!cmd) return;
    for (char *p = cmd; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p -= 32;
    if (!strcmp(cmd, "INFO")) {
        info();
    } else if (!strcmp(cmd, "CAPS")) {
        say("CAPS C5NB IQS CW SSB BDC TONE\r\n");    /* the page's probe: C5NB = this transceiver (an S3 starts "CAPS" too) */
    } else if (!strcmp(cmd, "ST")) {
        state();
    } else if (!strcmp(cmd, "ANT")) {
        ant = a1 && atoi(a1) ? 1u : 0u;
        ant_set();
        say("OK ANT %lu (%s)\r\n", (unsigned long)ant, C5NB_ANT_GPIO < 0 ? "no RF switch" : ant ? "U.FL" : "chip antenna");
    } else if (!strcmp(cmd, "LED")) {
        led_level = a1 ? (uint32_t)atoi(a1) : 12u;
        led(LED_IDLE);
        say("OK LED %lu\r\n", (unsigned long)led_level);
    } else if (!strcmp(cmd, "HEAP")) {
        say("HEAP free %u largest %u\r\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    } else {
        host_hold = hold;                            /* e.g. a modem probe: the beacon is not stopped for good */
        say("ERR commands: INFO CAPS ST ANT LED HEAP | FREQ FOFS GAIN IQS RAW RAWFOLD REARM NOTCH | CW SSB BDC TONE SCALE PA OFF\r\n");
    }
}

void app_main(void) {
    /* TXDC survives a reset (not a power cycle): a run leaves its last sample in it, with the injection on, and the PHY's start-up
     * calibration would null that instead of the leakage (ESP32-ATV, 2026-11-11). Cleared before the PHY starts. */
    REG_WRITE(TXDC_REG, REG_READ(TXDC_REG) & ~TXDC_IQ);
    if (C5NB_ANT_GPIO >= 0) {
        gpio_reset_pin(C5NB_ANT_GPIO);
        gpio_set_direction(C5NB_ANT_GPIO, GPIO_MODE_INPUT_OUTPUT);
        ant_set();
    }
    led(LED_IDLE);
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_NULL));
    ESP_ERROR_CHECK(esp_wifi_start());           /* brings the PHY up and calibrates it */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    const wifi_promiscuous_filter_t none = {.filter_mask = 0};
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous_filter(&none));   /* no frames: the driver task stays quiet */
    tx_init();
    rx_init();
    say("c5nb ready\r\n");
    info();

    char line[160];
    size_t used = 0;
    int64_t resume_at = 0;                       /* the beacon may (re)start from this time on */
    bool failed = false;                         /* the beacon could not start: wait for a command */
    for (;;) {
        if (!host_hold && !failed && tx_wants_air() && esp_timer_get_time() >= resume_at) {
            const int why = tx_air_run();
            if (why == 3) {                      /* the host: it gets BEACON_IDLE_US to send a command */
                used = 0;
                resume_at = esp_timer_get_time() + BEACON_IDLE_US;
                const char *pl = tx_pending_line();
                if (pl[0]) {                     /* a whole line BDC TEST read already */
                    strncpy(line, pl, sizeof(line) - 1);
                    line[sizeof(line) - 1] = 0;
                    handle(line);
                }
            } else if (why == 5) {
                host_hold = true;                /* BDC TEST forgotten: off until a command */
            } else {
                failed = true;
            }
            if (air_restart) {
                air_restart = false;
                resume_at = 0;
            }
            continue;
        }
        uint8_t c;
        if (usb_serial_jtag_ll_read_rxfifo(&c, 1)) {
            resume_at = esp_timer_get_time() + BEACON_IDLE_US;
            if (c == '\r') continue;
            if (c != '\n') {
                if (used < sizeof(line) - 1) line[used++] = (char)c;
                continue;
            }
            line[used] = 0;
            used = 0;
            if (line[0]) handle(line);
            if (air_restart) {                   /* CW ON, CW SET, BDC TEST ...: on the air again, now */
                air_restart = false;
                failed = false;
                resume_at = 0;
            }
            continue;
        }
        vTaskDelay(1);
    }
}
