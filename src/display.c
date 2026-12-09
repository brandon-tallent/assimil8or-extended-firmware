#include "patch.h"

/* High-contrast display modes.
 *
 * Text white normalizes every proportional glyph to white on black, or to
 * black on white when its background is a highlight (bright or colored) or
 * the text is darker than its background, so selections stay inverted.
 * Everything white also turns every remaining non-black pixel white as each
 * shadow rectangle is queued for the panel, which covers lines, meters, and
 * waveforms. Both change the shadow image itself, so screenshots show them. */

static u32 display_mode = DISPLAY_MODE_STOCK;

/* A color's components on the green scale, 0-63: red, green, blue. */
static void components(u32 color, u32 *rgb)
{
    u32 rgb565 = ((color & BYTE_MASK) << 8) | ((color >> 8) & BYTE_MASK); /* stored byte-swapped */
    rgb[0] = (rgb565 >> RGB565_RED_SHIFT) << 1;
    rgb[1] = (rgb565 >> RGB565_GREEN_SHIFT) & RGB565_GREEN_MASK;
    rgb[2] = (rgb565 & RGB565_BLUE_MASK) << 1;
}

static u32 luminance(u32 color)
{
    u32 rgb[3];
    components(color, rgb);
    /* Rec. 601 weights, scaled for the 0-63 components. */
    return rgb[0] * LUMA_RED_WEIGHT + rgb[1] * LUMA_GREEN_WEIGHT + rgb[2] * LUMA_BLUE_WEIGHT;
}

/* A dark gray or black, as page and panel bodies are. Anything brighter or
 * colored is a highlight: a selected row, a field being edited, a button. */
static int panel_color(u32 color)
{
    u32 rgb[3];
    components(color, rgb);
    u32 high = rgb[0] > rgb[1] ? rgb[0] : rgb[1], low = rgb[0] < rgb[1] ? rgb[0] : rgb[1];
    if (rgb[2] > high) high = rgb[2];
    if (rgb[2] < low) low = rgb[2];
    return high - low <= PANEL_SATURATION_MAX && luminance(color) < PANEL_LUMA_MAX;
}

/* colors[0] and colors[1] are the glyph call's foreground and background
 * stack arguments. Idempotent, so repeated calls from one text run agree. */
void display_glyph_colors(u32 *colors)
{
    if (display_mode == DISPLAY_MODE_STOCK) return;
    u32 foreground = colors[0] & OLED_PIXEL_MASK, background = colors[1] & OLED_PIXEL_MASK;
    if (foreground == background) return;
    /* Text on a highlight turns black on white even when it was the lighter
     * color (white on amber), so a selection stays visible. */
    int light_text = luminance(foreground) >= luminance(background) && panel_color(background);
    colors[0] = light_text ? OLED_PIXEL_WHITE : OLED_PIXEL_BLACK;
    colors[1] = light_text ? OLED_PIXEL_BLACK : OLED_PIXEL_WHITE;
}

void display_before_enqueue(u32 kind, u32 x, u32 y, u32 width, u32 height)
{
    if (display_mode != DISPLAY_MODE_ALL_WHITE || kind != OLED_TRANSFER_KIND_RECT) return;
    if (x >= OLED_SIDE || y >= OLED_SIDE) return;
    if (width > OLED_SIDE - x) width = OLED_SIDE - x;
    if (height > OLED_SIDE - y) height = OLED_SIDE - y;
    for (u32 row = y; row < y + height; ++row) {
        volatile u16 *pixel = (volatile u16 *)OLED_SHADOW_FRAMEBUFFER_BASE + row * OLED_SIDE + x;
        for (u32 column = 0; column < width; ++column, ++pixel)
            if (*pixel) *pixel = OLED_PIXEL_WHITE;
    }
}

/* Select a mode without forcing a redraw; the caller redraws. */
void display_select_mode(u32 mode)
{
    display_mode = mode;
}

int display_set_mode(u32 mode)
{
    if (mode > DISPLAY_MODE_ALL_WHITE) return 0;
    display_select_mode(mode);
    /* An impossible previous page makes the next display pass redraw the
     * whole current page in the new mode. */
    REG32(CDISPLAY_TASK_OBJECT + UI_PAGE_RENDER_PREVIOUS_PAGE) = ~0u;
    return 1;
}
