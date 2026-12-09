#include "ext.h"

/* The Poly page, after a slow second press of Zones on the Zones page. */

#define COLOR_GRAY 0x14a5u
#define ROW_DY     11
#define POLY_Y     13
#define NOTE_Y     (POLY_Y + 2 * ROW_DY)
#define POPUP_DY   6
#define Q16_ONE    0x10000u
#define MODES      (VOICES_MODE_LAST + 1u)

/* Off, On (Poly) or Key (key_notes.c). A Stereo/Right channel shows and sets
 * its master's, as Set 61 does. */
static u32 master(u32 c) { return c && channel_record(c)[CHANNEL_MODE] == CHANNEL_MODE_STEREO_RIGHT ? c - 1u : c; }

static void draw(u32 channel, u32 cursor, u32 editing)
{
    static const char *const values[] = {"Off", "On", "Key"};
    static const char *const notes[] = {"One zone at a time", "Zones overlap", "Ch+8 notes: key only"};
    u32 mode = voices_mode(master(channel));
    const char *value = values[mode];
    (void)cursor;
    ui_draw_proportional_text(UI_HEADING_FONT, LEFT_X, POLY_Y, "POLY", COLOR_TEAL, COLOR_BLACK, 1, 0);
    ui_draw_zone_label_blinking_when_synced(panel_selected_zone(), ZONE_LABEL_X, POLY_Y);
    ui_draw_proportional_text(UI_RENDER_DEFAULT_FONT_CONTEXT, LEFT_X, POLY_Y + ROW_DY, value, COLOR_BLACK, COLOR_SELECTED, 1, 0);
    ui_draw_proportional_text(UI_RENDER_DEFAULT_FONT_CONTEXT, LEFT_X, NOTE_Y, notes[mode],
                              COLOR_GRAY, COLOR_BLACK, 1, 0);
    if (editing)
        ui_render_parameter_row(UI_PARAMETER_ROW_STYLE, 0, POLY_Y + ROW_DY + POPUP_DY, value, "Poly", "", 0,
                                POPUP_BACKGROUND_FROM_STYLE, 0);
}

static u32 revision(void)
{
    u32 c = panel_selected_channel();
    return (voices_mode(master(c)) * 31 + panel_selected_zone()) * 31 + REG32(ZONE_EDITOR_SELECTION_SYNC_INDEX);
}
static void step(u32 channel, u32 cursor, s32 delta)
{
    s32 mode = (s32)voices_mode(master(channel)) + (delta > 0) - (delta < 0);
    (void)cursor;
    if (mode >= 0) poly_set(master(channel), (u32)mode);
}
static void position(u32 channel, u32 cursor, u32 q16)
{
    (void)cursor;
    poly_set(master(channel), q16 >= Q16_ONE ? VOICES_MODE_LAST : q16 * MODES / Q16_ONE);
}
static void no_sample(u32 channel) { (void)channel; }

static const struct panel_page poly_page = {1, draw, step, position, revision, no_sample, 0, 0, 0, 0, 1, 0};

void poly_page_init(void) { patch_zones_page = &poly_page; }
