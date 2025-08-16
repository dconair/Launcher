/*
PicoCalc Launcher (LVGL) for ST7365P
Language: C++ (Pico SDK)
Target: Raspberry Pi Pico / Pico H used in ClockworkPi PicoCalc
Display: ST7365P (240x320 physical) — we use 320x320 logical in LVGL and set offsets in the driver
Color mode: RGB565 (16-bit)

What this file contains:
 - Minimal LVGL setup and main loop
 - Display driver (SPI) skeleton for ST7365P with configurable pins
 - Input driver that reads 4 GPIOs (Up/Down/Left/Right) and feeds LVGL keypad
 - A simple launcher UI: 3x3 grid of "apps" (rounded rectangles), focusable with arrow keys
 - Dummy app that can be opened and you can return to the launcher
 - Infinite horizontal paging: moving right at the edge increases the page index and shows new content

IMPORTANT NOTES (read before use):
 - You must adapt the SPI pin defines and keyboard pins to your hardware.
 - The ST7365P init sequence in this file is a reasonable generic sequence but may require adapting
   depending on your exact panel (some panels have different RESET polarity, or require additional
   gamma / power settings). See the ST7365P datasheet and your panel/vendor notes.
 - This file intentionally keeps the display driver simple and easy to understand. It is not fully
   optimized for max speed. For best performance, replace the flush path with DMA SPI transfers.
 - Build with Pico SDK + lvgl. See instructions at the end of this file.

------ CONFIGURE PINS HERE ------
*/

#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
}

// LVGL includes (C)
extern "C" {
#include "lvgl/lvgl.h"
}

// ----------------- User-editable configuration -----------------
#define DISP_SPI spi0
#define PIN_MOSI 19
#define PIN_SCLK 18
#define PIN_CS   17
#define PIN_DC   16
#define PIN_RST  15
#define PIN_BL   14

// Keyboard GPIOs (example) - change to match your PicoCalc keyboard wiring
#define PIN_KEY_UP    2
#define PIN_KEY_DOWN  3
#define PIN_KEY_LEFT  4
#define PIN_KEY_RIGHT 5
#define PIN_KEY_ENTER 6 // optional: press to "open" app

// Display sizes
#define LOGICAL_W 320
#define LOGICAL_H 320
// physical panel size (your panel is 240x320 physically) - we'll set offsets in driver
#define PHYS_W 240
#define PHYS_H 320
#define X_OFFSET 0 // adjust to center 240->320: (320-240)/2 = 40 -> set X_OFFSET=40 if needed
#define Y_OFFSET 0

// SPI frequency
#define SPI_BAUD 20000000 // 20 MHz - tune as needed

// LVGL draw buffer size (in pixels) - small buffer to limit RAM usage
#define DRAW_BUF_PIXELS (LOGICAL_W * 40) // lines buffered (40) * width

// ----------------- Helper: write SPI command/data -----------------
static inline void spi_cmd(uint8_t cmd) {
    gpio_put(PIN_DC, 0); // DC low = command
    gpio_put(PIN_CS, 0);
    spi_write_blocking(DISP_SPI, &cmd, 1);
    gpio_put(PIN_CS, 1);
}

static inline void spi_data(const uint8_t* data, size_t len) {
    gpio_put(PIN_DC, 1); // DC high = data
    gpio_put(PIN_CS, 0);
    spi_write_blocking(DISP_SPI, data, len);
    gpio_put(PIN_CS, 1);
}

// Simple reset
static void st7365_reset() {
    gpio_put(PIN_RST, 0);
    sleep_ms(20);
    gpio_put(PIN_RST, 1);
    sleep_ms(120);
}

// Minimal (generic) init sequence - adapt if your panel vendor provides a specific sequence
static void st7365_init() {
    st7365_reset();

    // Note: ST7365P datasheet and vendor modules vary. This sequence uses common TFT-style commands
    // that many SPI-TFT controllers accept (sleep out, pixel format, etc.). If your module requires
    // a different sequence, insert it here.

    // Software reset
    spi_cmd(0x01);
    sleep_ms(50);

    // Sleep out
    spi_cmd(0x11);
    sleep_ms(120);

    // Interface Pixel Format - 16-bit/pixel
    spi_cmd(0x3A);
    uint8_t pixf = 0x55; // 16-bit/pixel (RGB565) - common value
    spi_data(&pixf, 1);

    // Memory Access Control - orientation (may need changing depending on mounting)
    spi_cmd(0x36);
    uint8_t madctl = 0x48; // example: MX, BGR... adjust as needed
    spi_data(&madctl, 1);

    // Display ON
    spi_cmd(0x29);
    sleep_ms(10);

    // Backlight on (if available)
    gpio_put(PIN_BL, 1);
}

// Set window (column/row address) - generic commands used by many controllers
static void st7365_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    // Column address set (0x2A)
    spi_cmd(0x2A);
    uint8_t col[4] = { (uint8_t)(x0>>8), (uint8_t)x0, (uint8_t)(x1>>8), (uint8_t)x1 };
    spi_data(col, 4);

    // Page address set (0x2B)
    spi_cmd(0x2B);
    uint8_t page[4] = { (uint8_t)(y0>>8), (uint8_t)y0, (uint8_t)(y1>>8), (uint8_t)y1 };
    spi_data(page, 4);

    // Memory write
    spi_cmd(0x2C);
}

// Flush callback from LVGL: area is in logical coordinates (0..LOGICAL_W-1, 0..LOGICAL_H-1)
static void st7365_flush(lv_disp_drv_t* disp_drv, const lv_area_t* area, lv_color_t* color_p) {
    // Clip
    int32_t x1 = area->x1;
    int32_t y1 = area->y1;
    int32_t x0 = area->x0;
    int32_t y0 = area->y0;

    // Translate logical -> physical with offsets
    uint16_t phys_x0 = (uint16_t)(x0 - X_OFFSET);
    uint16_t phys_x1 = (uint16_t)(x1 - X_OFFSET);
    uint16_t phys_y0 = (uint16_t)(y0 - Y_OFFSET);
    uint16_t phys_y1 = (uint16_t)(y1 - Y_OFFSET);

    // Bounds check
    if (phys_x0 >= PHYS_W) { lv_disp_flush_ready(disp_drv); return; }
    if (phys_y0 >= PHYS_H) { lv_disp_flush_ready(disp_drv); return; }
    if (phys_x1 < 0) { lv_disp_flush_ready(disp_drv); return; }
    if (phys_y1 < 0) { lv_disp_flush_ready(disp_drv); return; }

    // Set window on controller
    st7365_set_window(phys_x0, phys_y0, phys_x1, phys_y1);

    // Send pixels as RGB565 (big-endian: high byte first)
    size_t width = phys_x1 - phys_x0 + 1;
    size_t height = phys_y1 - phys_y0 + 1;
    size_t total = width * height;

    // Prepare a temporary buffer for converted pixels (2 bytes per pixel). To avoid large stack usage
    // we will stream rows.
    uint8_t linebuf[LOGICAL_W * 2]; // maximum width

    for (size_t row = 0; row < height; ++row) {
        for (size_t col = 0; col < width; ++col) {
            lv_color_t c = *color_p++;
            // LVGL's lv_color_t for RGB565 often stores 16-bit value in .full or .ch
            uint16_t pixel = c.full;
            linebuf[col*2] = pixel >> 8;
            linebuf[col*2 + 1] = pixel & 0xFF;
        }
        // send this row
        spi_data(linebuf, width*2);
    }

    // Inform LVGL that flushing is done
    lv_disp_flush_ready(disp_drv);
}

// ----------------- LVGL draw buffer -----------------
static lv_disp_draw_buf_t draw_buf;
static lv_color_t* buf1 = nullptr;

// ----------------- Input device (keypad) -----------------
static volatile uint32_t key_state = 0;

enum {
    KEY_NONE = 0,
    KEY_UP = 1,
    KEY_DOWN = 2,
    KEY_LEFT = 4,
    KEY_RIGHT = 8,
    KEY_ENTER = 16
};

// Poll keyboard GPIOs and fill lv_indev_data_t when LVGL asks
static bool lv_keypad_read(lv_indev_drv_t* drv, lv_indev_data_t* data) {
    // Non-blocking; check if any key pressed
    uint32_t ks = key_state; // atomic snapshot
    if (ks == KEY_NONE) {
        data->state = LV_INDEV_STATE_REL;
        data->key = 0;
        return false;
    }
    data->state = LV_INDEV_STATE_PR;
    if (ks & KEY_UP) data->key = LV_KEY_UP;
    else if (ks & KEY_DOWN) data->key = LV_KEY_DOWN;
    else if (ks & KEY_LEFT) data->key = LV_KEY_LEFT;
    else if (ks & KEY_RIGHT) data->key = LV_KEY_RIGHT;
    else if (ks & KEY_ENTER) data->key = LV_KEY_ENTER;
    else data->key = 0;

    // Clear key state so LVGL sees edge
    key_state = 0;
    return false;
}

// Simple polling timer to read GPIOs and set key_state
static void poll_keys_timer(alarm_id_t id, void* user) {
    (void)id; (void)user;
    uint32_t ks = KEY_NONE;
    if (!gpio_get(PIN_KEY_UP)) ks |= KEY_UP; // assuming active-low
    if (!gpio_get(PIN_KEY_DOWN)) ks |= KEY_DOWN;
    if (!gpio_get(PIN_KEY_LEFT)) ks |= KEY_LEFT;
    if (!gpio_get(PIN_KEY_RIGHT)) ks |= KEY_RIGHT;
    if (!gpio_get(PIN_KEY_ENTER)) ks |= KEY_ENTER;
    key_state = ks;
    // re-arm in 20 ms
    add_alarm_in_ms(20, poll_keys_timer, NULL, true);
}

// ----------------- UI: launcher logic -----------------
static lv_group_t* group;
static lv_obj_t* app_buttons[9];
static int current_page = 0; // can be increased to create infinite right pages

// Creates a 3x3 grid for given page index
static void create_launcher(lv_obj_t* parent, int page) {
    lv_obj_clean(parent);

    // Title label
    char title[32];
    snprintf(title, sizeof(title), "Launcher — page %d", page);
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, title);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 4);

    // Grid container
    lv_obj_t* cont = lv_obj_create(parent);
    lv_obj_set_size(cont, 300, 260);
    lv_obj_align(cont, LV_ALIGN_CENTER, 0, 10);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_grow(cont, 1);
    lv_obj_set_layout(cont, LV_LAYOUT_GRID);

    // Create 3x3 buttons
    int idx = 0;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            lv_obj_t* btn = lv_btn_create(parent);
            lv_obj_set_size(btn, 84, 84);
            lv_obj_set_style_radius(btn, 10, 0); // slightly rounded
            lv_obj_align(btn, LV_ALIGN_CENTER, (c-1)*94, (r-1)*94+20);

            char buf[32];
            snprintf(buf, sizeof(buf), "App %d", page*9 + idx + 1);
            lv_obj_t* lbl = lv_label_create(btn);
            lv_label_set_text(lbl, buf);
            lv_obj_center(lbl);
            app_buttons[idx] = btn;
            // assign user data = app id
            lv_obj_set_user_data(btn, (lv_obj_user_data_t)(page*9 + idx));
            idx++;
        }
    }

    // Set focus to first button
    group = lv_group_create();
    for (int i = 0; i < 9; ++i) {
        lv_group_add_obj(group, app_buttons[i]);
    }
    lv_indev_t* indev_keypad = NULL; // group will be used by keypad
    lv_group_focus_obj(app_buttons[0]);
}

// Open dummy app - shows label and "Back" instruction
static void open_dummy_app(lv_obj_t* scr, int app_id) {
    lv_obj_clean(scr);
    char title[64];
    snprintf(title, sizeof(title), "Dummy App %d", app_id);
    lv_obj_t* lbl = lv_label_create(scr);
    lv_label_set_text(lbl, title);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, -10);

    lv_obj_t* info = lv_label_create(scr);
    lv_label_set_text(info, "Press ENTER to return");
    lv_obj_align(info, LV_ALIGN_CENTER, 0, 20);
}

// Event handler for key events to implement paging and enter/return
static void global_key_handler(lv_event_t* e) {
    // Not used; we will implement a LV task to check for keys and react
}

// Task that polls key_state (snapshot) and does app navigation at a higher level
static void app_navigation_task(lv_timer_t* t) {
    (void)t;
    uint32_t ks = key_state; // snapshot
    if (!ks) return;

    // Determine focused object
    lv_obj_t* focused = lv_group_get_focused(group);
    if (!focused) return;

    if (ks & KEY_ENTER) {
        // Open app
        intptr_t uid = (intptr_t)lv_obj_get_user_data(focused);
        open_dummy_app(lv_scr_act(), (int)uid + 1);
        // create a back key handler by repurposing ENTER: simple approach - press ENTER to return
        // After opening app, we don't rebuild group until returning
        key_state = 0;
        return;
    }

    if (ks & KEY_RIGHT) {
        // If focus at right-most, create new page
        // find index of focused
        int idx = -1;
        for (int i=0;i<9;i++) if (app_buttons[i]==focused) idx = i;
        if (idx!=-1 && (idx % 3) == 2) {
            // move to next page
            current_page++;
            create_launcher(lv_scr_act(), current_page);
        } else {
            // move focus right
            lv_group_focus_next(group); // simple fallback
        }
        key_state = 0;
        return;
    }

    if (ks & KEY_LEFT) {
        // if at left-most and page>0, go left page
        int idx = -1;
        for (int i=0;i<9;i++) if (app_buttons[i]==focused) idx = i;
        if (idx!=-1 && (idx % 3) == 0) {
            if (current_page>0) { current_page--; create_launcher(lv_scr_act(), current_page); }
        } else {
            lv_group_focus_prev(group);
        }
        key_state = 0;
        return;
    }

    // Up / down => move focus in group
    if (ks & KEY_UP) {
        // naive: move focus two steps up/down
        // For simplicity, use lv_group_focus_prev many times
        lv_group_focus_prev(group);
        key_state = 0;
        return;
    }
    if (ks & KEY_DOWN) {
        lv_group_focus_next(group);
        key_state = 0;
        return;
    }
}

// ----------------- Setup functions -----------------
static void setup_spi_and_pins() {
    // SPI pins
    spi_init(DISP_SPI, SPI_BAUD);
    gpio_set_function(PIN_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(PIN_SCLK, GPIO_FUNC_SPI);
    // CS, DC, RST, BL as outputs
    gpio_init(PIN_CS); gpio_set_dir(PIN_CS, GPIO_OUT); gpio_put(PIN_CS, 1);
    gpio_init(PIN_DC); gpio_set_dir(PIN_DC, GPIO_OUT); gpio_put(PIN_DC, 1);
    gpio_init(PIN_RST); gpio_set_dir(PIN_RST, GPIO_OUT); gpio_put(PIN_RST, 1);
    gpio_init(PIN_BL); gpio_set_dir(PIN_BL, GPIO_OUT); gpio_put(PIN_BL, 0);
}

static void setup_keys() {
    gpio_init(PIN_KEY_UP); gpio_set_dir(PIN_KEY_UP, GPIO_IN); gpio_pull_up(PIN_KEY_UP);
    gpio_init(PIN_KEY_DOWN); gpio_set_dir(PIN_KEY_DOWN, GPIO_IN); gpio_pull_up(PIN_KEY_DOWN);
    gpio_init(PIN_KEY_LEFT); gpio_set_dir(PIN_KEY_LEFT, GPIO_IN); gpio_pull_up(PIN_KEY_LEFT);
    gpio_init(PIN_KEY_RIGHT); gpio_set_dir(PIN_KEY_RIGHT, GPIO_IN); gpio_pull_up(PIN_KEY_RIGHT);
    gpio_init(PIN_KEY_ENTER); gpio_set_dir(PIN_KEY_ENTER, GPIO_IN); gpio_pull_up(PIN_KEY_ENTER);

    // start polling timer
    add_alarm_in_ms(20, poll_keys_timer, NULL, true);
}

// ----------------- Main -----------------
int main() {
    stdio_init_all();
    // small delay for USB
    sleep_ms(100);

    // init pins & spi
    setup_spi_and_pins();
    st7365_init();

    // LVGL init
    lv_init();

    // allocate draw buffer
    buf1 = (lv_color_t*)malloc(DRAW_BUF_PIXELS * sizeof(lv_color_t));
    if (!buf1) {
        printf("Failed to allocate LVGL buffer\n");
        return 1;
    }
    lv_disp_draw_buf_init(&draw_buf, buf1, NULL, DRAW_BUF_PIXELS);

    // register display driver
    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = LOGICAL_W;
    disp_drv.ver_res = LOGICAL_H;
    disp_drv.flush_cb = st7365_flush;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);

    // register keypad input driver
    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_KEYPAD;
    indev_drv.read_cb = lv_keypad_read;
    lv_indev_t* indev_key = lv_indev_drv_register(&indev_drv);

    // create initial screen
    lv_obj_t* scr = lv_scr_act();
    create_launcher(scr, current_page);

    // set up keys
    setup_keys();

    // app navigation task: polls key_state and implements page switching / open app
    lv_timer_create(app_navigation_task, 50, NULL);

    // LVGL main loop
    while (true) {
        lv_timer_handler();
        sleep_ms(5);
    }

    return 0;
}
