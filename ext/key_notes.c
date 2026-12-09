#include "ext.h"

/* Key notes: a channel set to Key plays the notes that arrive 8 MIDI channels
 * above the one it listens on as it plays its own, and mix_fx.c keeps that
 * voice out of the outputs and sends while the compressors still hear it. */

#define STATUS_NOTE_OFF 8u
#define STATUS_NOTE_ON  9u

volatile u8 key_only;
u8 key_channels;
static u8 heard_on_key;   /* the status being received came on a key channel */

/* A Note On or Off on a key channel is kept as if on the channel it keys. */
static u8 key_status(const u8 *rx, u8 status, u8 kept)
{
    u32 kind = status >> MIDI_STATUS_NIBBLE_SHIFT, basic = rx[MIDI_RX_BASIC_CHANNEL] & MIDI_CHANNEL_MASK;
    u32 keyed = ((status & MIDI_CHANNEL_MASK) - KEY_CHANNEL_OFFSET) & MIDI_CHANNEL_MASK;
    heard_on_key = (kind == STATUS_NOTE_OFF || kind == STATUS_NOTE_ON) &&
                   ((keyed - basic) & MIDI_CHANNEL_MASK) < voices_channels();
    if (!heard_on_key) return kept;
    if (rx[MIDI_RX_CHANNEL_MODE] == MIDI_MODE_OMNI) keyed = basic;
    return (u8)((status & ~MIDI_CHANNEL_MASK) | keyed);
}

/* A key note plays only on a channel set to Key; any other note there
 * makes the channel heard again. */
static int key_note(const u8 *m)
{
    u32 c, zone; s32 note;
    int routed = voices_route(m, &c, &zone, &note);
    if (heard_on_key && (!routed || !((key_channels >> c) & 1u))) return 1;
    if (routed && (m[0] >> MIDI_STATUS_NIBBLE_SHIFT) == STATUS_NOTE_ON && m[2]) {
        if (heard_on_key) key_only |= (u8)(1u << c);
        else key_only &= (u8)~(1u << c);
    }
    return patch_voice_hook ? pool_note(m) : 0;
}

void key_notes_foreground(void)
{
    u32 keys = 0;
    for (u32 c = 0; c < PRESET_CHANNELS; ++c)
        if (KEY_NOTES && voices_mode(c) == VOICES_KEY && channel_record(c)[CHANNEL_MODE] == CHANNEL_MODE_MASTER) keys |= 1u << c;
    key_channels = (u8)keys;
    if (key_only & ~keys) key_only &= (u8)keys;
    u8 (*status)(const u8 *, u8, u8) = keys ? key_status : 0;
    int (*note)(const u8 *) = keys ? key_note : patch_voice_hook ? pool_note : 0;
    if (patch_status_hook != status) patch_status_hook = status;
    if (patch_note_hook != note) patch_note_hook = note;
}
