#include "ext.h"

/* Utilities: the processor load, right-aligned in the title band. It is the
 * mean share of each audio frame that the audio interrupt takes, over about
 * 250 ms, with a green, yellow or red square. Display only. */

int sprintf(char *buffer, const char *format, ...);
u32 ui_text_metric_measure(u32 font, const char *text, u32 scale, u32 spacing);

/* Cycles in one 48 kHz frame, and the audio interrupt's cycles outside the
 * renderer span patch_render measures (emulator: entry 16, before the span
 * 716, after it 196, wrapper exit about 100). */
#define FRAME_CYCLES          20800u
#define IRQ_OUTSIDE_CYCLES    1050u
/* Yellow and red, in percent of a frame, from the emulator's load table on the
 * 8-note rig (patch/README.md "Load readout"): main-loop passes fall from
 * 49.7k a second at 40% to 6.3k at 83% and stop near 91%. A voice start
 * adds up to 5,000 cycles to a frame. Recalibrate on the module. */
#define LOAD_YELLOW_PERCENT   70u
#define LOAD_RED_PERCENT      80u
#define UPDATE_TICKS          240u    /* about 250 ms */
#define OVERRUN_HOLD_TICKS    1920u   /* red stays 2 s after a frame overran */
#define PERCENT_MAX           100u
/* Layout: the title band is rows 12-26 (utilities_menu_draw_title). */
#define BAND_Y                12
#define BAND_HEIGHT           15
#define TEXT_Y                12
#define SQUARE_SIDE           7
#define SQUARE_Y              15
#define SQUARE_GAP            3
#define WIDEST_TEXT           "Load 100%"
#define TEXT_BYTES            12u
#define COLOR_GREEN           0xc007u
#define COLOR_YELLOW          0xc0ffu
#define COLOR_RED             0x00f8u

static struct {
    u32 shown;           /* nonzero once the readout is on screen */
    u32 calls, total;    /* the window's starting counts */
    u32 window_tick, red_until;
    u32 percent, color;
} meter;

static u32 task_word(const u32 *task, u32 offset) { return task[offset / sizeof(u32)]; }

static void start_window(u32 now)
{
    meter.calls = counters.render_calls;
    meter.total = patch_render_cycles_total;
    meter.window_tick = now;
}

static void draw(void)
{
    char text[TEXT_BYTES];
    u32 font = UI_RENDER_DEFAULT_FONT_CONTEXT;
    sprintf(text, "Load %u%%", meter.percent);
    s32 text_x = (s32)(OLED_SIDE - ui_text_metric_measure(font, text, 1, 0));
    s32 left = (s32)(OLED_SIDE - ui_text_metric_measure(font, WIDEST_TEXT, 1, 0)) - SQUARE_GAP - SQUARE_SIDE;
    REG32(OLED_TRANSFER_BATCH_GATE)++;
    oled_shadow_fill_rect((u32)left, BAND_Y, OLED_SIDE - (u32)left, BAND_HEIGHT, COLOR_BLACK);
    oled_shadow_fill_rect((u32)(text_x - SQUARE_GAP - SQUARE_SIDE), SQUARE_Y, SQUARE_SIDE, SQUARE_SIDE, meter.color);
    ui_draw_proportional_text(font, text_x, TEXT_Y, text, COLOR_WHITE, COLOR_BLACK, 1, 0);
    REG32(OLED_TRANSFER_BATCH_GATE)--;
    oled_enqueue_transfer(OLED_TRANSFER_KIND_RECT, (u32)left, BAND_Y, OLED_SIDE - (u32)left, BAND_HEIGHT);
}

static void load_meter_page(u32 *task)
{
    u32 now = REG32(TICKS);
    if (task_word(task, DISPLAY_TASK_SCREEN_STATE) != UI_STATE_UTILITIES) { meter.shown = 0; return; }
    /* Entering the list, or a redraw of the whole page: the stock pass
     * cleared the band. Draw from a fresh window on the next pass. */
    if (task_word(task, DISPLAY_TASK_PREVIOUS_SCREEN_STATE) != UI_STATE_UTILITIES ||
        task_word(task, UI_PAGE_RENDER_PREVIOUS_PAGE) != task_word(task, DISPLAY_TASK_PAGE)) {
        meter.shown = 0;
        start_window(now);
        patch_render_cycles_peak = 0;
        return;
    }
    if (meter.shown && now - meter.window_tick < UPDATE_TICKS) return;
    u32 frames = counters.render_calls - meter.calls;
    if (!frames) return;
    u32 mean = (patch_render_cycles_total - meter.total) / frames;
    u32 peak = patch_render_cycles_peak;
    patch_render_cycles_peak = 0;
    start_window(now);
    if (peak + IRQ_OUTSIDE_CYCLES >= FRAME_CYCLES) meter.red_until = now + OVERRUN_HOLD_TICKS;
    u32 percent = (mean + IRQ_OUTSIDE_CYCLES) * PERCENT_MAX / FRAME_CYCLES;
    if (percent > PERCENT_MAX) percent = PERCENT_MAX;
    u32 color = percent >= LOAD_RED_PERCENT || (s32)(meter.red_until - now) > 0 ? COLOR_RED
        : percent >= LOAD_YELLOW_PERCENT ? COLOR_YELLOW : COLOR_GREEN;
    if (meter.shown && percent == meter.percent && color == meter.color) return;
    meter.percent = percent;
    meter.color = color;
    meter.shown = 1;
    draw();
}

void load_meter_init(void) { meter.shown = 0; meter.red_until = 0; patch_utilities_hook = load_meter_page; }
