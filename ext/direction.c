#include "ext.h"
#include "mix_fx.h"

/* Playback direction: Ping-Pong loops and Reverse under CV. The stock voice
 * plays forward only; Reverse plays a reversed copy of the sample (buffers 2
 * and 3) with mirrored positions. A flip here does the same while a voice
 * plays: it swaps the channel's resolved sample rows to the other copy,
 * mirrored, and moves the playhead to the same audio in that copy. The hook
 * runs each frame before the playheads advance (grain.S). */

/* The resolved control page the renderer reads, a row of eight lanes each. */
#define RESOLVED_ROWS          0x9ffff500u /* AUDIO_RENDER_RESOLVED_CONTROL_BASE */
#define ROW_SAMPLE_START       0x20u       /* 1/32 frames */
#define ROW_LOOP_START         0x40u       /* 1/32 frames; the low bits are flags */
#define ROW_LOOP_LENGTH        0x60u       /* 1/32 frames; the low bits are flags */
#define ROW_SAMPLE_END         0x80u
#define ROW_FRAMES             0xa0u
#define ROW_PCM                0xc0u       /* the PCM address x 8, less PCM_ROW_LEAD */
#define CONTROL_BANK_A         0x9ffff300u /* AUDIO_RENDER_CONTROL_BANK_A_BASE: the foreground's banks, rows as above */
#define CONTROL_BANK_B         0x9ffff400u /* AUDIO_RENDER_CONTROL_BANK_B_BASE */
#define ROW_FLAGS              31u
#define POSITION_SHIFT         5u          /* 1/32 frames */
#define PCM_ROW_PER_BYTE_SHIFT 3u
#define PCM_ROW_LEAD           2032u       /* 63.5 frames: the sinc window's half */
#define PLAYHEAD_VECTOR        0x9ffff9c0u /* AUDIO_RENDER_PLAYHEAD_VECTOR_BASE: 64-bit, frame in the high word */
#define CHANNEL_REVERSE        0x265u
#define STEP_TO_Q32            (32u - AUDIO_STEP_SHIFT)
#define ROW_TO_Q32             (32u - POSITION_SHIFT)
#define SAMPLE_PADDING_FRAMES  (2u * SAMPLE_GUARD_FRAMES)
#define FRAME_BYTES            4u
#define GATE_RISE_CLEAR        0u          /* patch_frame_gates bytes */
#define GATE_LOOPING           1u
#define CV_HIGH                9830        /* 1.5 V */
#define CV_LOW                 4915        /* 0.75 V */
#define CV_NEVER               0x7fff      /* a threshold no CV sample passes */
#define POSITION_NONE          0xffffffffu /* the waveform widget's: no marker */

/* The settings: two bytes a channel at the end of the preset's extension
 * bytes, after the mix effects'. Zero is off. */
_Static_assert(sizeof(struct mix_settings) <= DIRECTION_EXTRAS_OFFSET, "mix settings reach the direction bytes");
static u8 *settings(u32 c) { return patch_live.extension + DIRECTION_EXTRAS_OFFSET + 2u * c; }

enum { ROW_SS, ROW_LS, ROW_LL, ROW_SE, ROW_N, ROW_P, ROWS };
static const u16 row_offset[ROWS] = {ROW_SAMPLE_START, ROW_LOOP_START, ROW_LOOP_LENGTH, ROW_SAMPLE_END, ROW_FRAMES, ROW_PCM};

/* What the foreground publishes. The fields every frame reads share the
 * first cache line; each lane's copies follow. */
struct copies {
    u32 base_pcm[ZONES];   /* the PCM row of each zone's copy as published, 0 if it has no other copy */
    u32 delta[ZONES];      /* the other copy's PCM row less that one */
};
/* What direction_fast.S reads to decide whether a frame needs the full hook:
 * a lane mask each, all ones or zero, and the CV sample's byte offsets. */
struct fast_lanes {
    u16 ping_pong[PRESET_CHANNELS];        /* leaders that turn at loop ends */
    u16 leader[PRESET_CHANNELS];           /* leaders, whose note starts set the direction */
    u8 cv_byte[2 * PRESET_CHANNELS];       /* their CV sample's two bytes in EQ_CV_SAMPLES */
};
struct table {
    u8 lanes;                              /* a bit for each lane the hook looks after */
    u8 flags[PRESET_CHANNELS];             /* DIRECTION_* */
    u8 leader[PRESET_CHANNELS];            /* the lane whose flips this one follows (a Stereo/Right side follows its master) */
    signed char input[PRESET_CHANNELS];    /* the CV sample the Reverse route reads, or -1 */
    struct fast_lanes fast __attribute__((aligned(16)));
    struct copies copies[PRESET_CHANNELS] __attribute__((aligned(CACHE_LINE_BYTES)));
} __attribute__((aligned(CACHE_LINE_BYTES)));
static struct table tables[2];
static volatile u32 live;
const struct fast_lanes *volatile direction_fast_live;

/* The full hook's state as direction_fast.S compares it, kept by the full hook. */
struct fast_state {
    s16 cv_above[PRESET_CHANNELS];         /* a CV sample above this crosses: the other hysteresis threshold, or CV_NEVER */
    u16 cv_high[PRESET_CHANNELS];          /* all ones while the lane's CV is high */
    u32 shown_pcm[PRESET_CHANNELS];        /* a flipped lane's mirrored PCM row */
    u32 flipped[PRESET_CHANNELS];          /* all ones while flipped */
    const struct fast_lanes *seen;         /* the lanes these were kept for */
    u32 warm;                              /* the next code line to preload */
};
struct fast_state direction_fast_state __attribute__((aligned(CACHE_LINE_BYTES)));
_Static_assert(__builtin_offsetof(struct fast_lanes, cv_byte) == 32, "direction_fast.S offsets");
_Static_assert(__builtin_offsetof(struct fast_state, seen) == 96 && __builtin_offsetof(struct fast_state, warm) == 100,
               "direction_fast.S offsets");

/* The interrupt's state: the flags each frame reads in one line, then each
 * lane's rows while it is flipped, as published and as written. */
static struct { u8 flipped, cv_high; } hot __attribute__((aligned(CACHE_LINE_BYTES)));
static struct { u32 base[ROWS], shown[ROWS]; } rows[PRESET_CHANNELS];

/* The full hook's code, which direction_fast.S preloads a line a frame: it runs too rarely to stay cached. */
#define AUDIO_CODE __attribute__((section(".text.direction_audio")))

static volatile u32 *row(u32 r, u32 lane) { return (volatile u32 *)(RESOLVED_ROWS + row_offset[r] + lane * 4u); }
static volatile u64 *playhead(u32 lane) { return (volatile u64 *)(PLAYHEAD_VECTOR + lane * 8u); }

/* The other copy's PCM row for the published rows, or 0. */
AUDIO_CODE static u32 delta_for(const struct copies *k, u32 pcm)
{
    for (u32 z = 0; z < ZONES; ++z)
        if (k->base_pcm[z] && k->base_pcm[z] == pcm) return k->delta[z];
    return 0;
}

/* Write rows into a page: the resolved one, or a bank. */
AUDIO_CODE static void put_rows(u32 page, u32 lane, const u32 *v)
{
    for (u32 r = 0; r < ROWS; ++r) *(volatile u32 *)(page + row_offset[r] + lane * 4u) = v[r];
}

/* Write the lane's rows: the published ones, or their mirror image. The
 * renderer copies a lane's rows from a bank on most frames, so the bank that
 * holds this zone's rows gets them too; a bank holding another zone's (a
 * change waiting for the next note) is left alone. */
AUDIO_CODE static void show(u32 lane, u32 flipped, u32 delta)
{
    const u32 *b = rows[lane].base;
    u32 *m = rows[lane].shown, before = m[ROW_P];
    const u32 *v = b;
    if (flipped) {
        u32 n = b[ROW_N], loop = b[ROW_LS] & ~ROW_FLAGS, length = b[ROW_LL] & ~ROW_FLAGS;
        m[ROW_SS] = n - b[ROW_SE];
        m[ROW_SE] = n - b[ROW_SS];
        m[ROW_LS] = (loop + length <= n ? n - loop - length : 0) | (b[ROW_LS] & ROW_FLAGS);
        m[ROW_LL] = b[ROW_LL];
        m[ROW_N] = n;
        m[ROW_P] = b[ROW_P] + delta;
        v = m;
    }
    put_rows(RESOLVED_ROWS, lane, v);
    for (u32 bank = CONTROL_BANK_A; bank <= CONTROL_BANK_B; bank += CONTROL_BANK_B - CONTROL_BANK_A) {
        u32 pcm = *(volatile u32 *)(bank + ROW_PCM + lane * 4u);
        if (pcm == b[ROW_P] || pcm == before) put_rows(bank, lane, v);
    }
}

/* Read the published rows of a lane that is not flipped. */
AUDIO_CODE static void capture(u32 lane)
{
    for (u32 r = 0; r < ROWS; ++r) rows[lane].base[r] = *row(r, lane);
}

/* The full hook: direction_fast.S runs it on frames where something may happen. */
void direction_fast(void);
AUDIO_CODE void direction_slow(void)
{
    const struct table *t = &tables[live];
    u32 rises = (u8)~patch_frame_gates[GATE_RISE_CLEAR], looping = patch_frame_gates[GATE_LOOPING];
    u32 flipped = hot.flipped, high_now = hot.cv_high, todo = 0, target = 0, turns = 0;
    u64 turn_at[PRESET_CHANNELS];

    for (u32 m = t->lanes | flipped; m; m &= m - 1u) {
        u32 c = (u32)__builtin_ctz(m), bit = 1u << c, changed = 0;
        __builtin_prefetch(&rows[c]);
        __builtin_prefetch(&t->copies[c]);
        /* The renderer copies a lane's rows from the foreground's banks, on
         * some frames or every frame; the sample's row shows it. Only other
         * rows than before are a change. */
        if ((flipped & bit) && *row(ROW_P, c) != rows[c].shown[ROW_P]) {
            u32 before[ROWS];
            memcpy(before, rows[c].base, sizeof(before));
            capture(c);
            changed = memcmp(before, rows[c].base, sizeof(before)) != 0;
            u32 delta = delta_for(&t->copies[c], rows[c].base[ROW_P]);
            if (delta) show(c, 1, delta); else flipped &= ~bit;
        }
        if (!(t->lanes & bit)) { if (flipped & bit) todo |= bit; continue; } /* back to forward */
        if (t->leader[c] != c) continue;
        u32 high = 0, was = (high_now >> c) & 1u;
        if (t->input[c] >= 0) {
            s32 v = ((volatile s16 *)EQ_CV_SAMPLES)[t->input[c]];
            high = was ? v >= CV_LOW : v > CV_HIGH;
        }
        high_now = (high_now & ~bit) | (high << c);
        /* The CV sets the direction at the note's start and as it crosses. */
        if (rises & bit) { todo |= bit; target |= high << c; }
        else if (high != was) { todo |= bit; target |= high << c; }
        else if ((t->flags[c] & DIRECTION_PING_PONG) && (looping & bit) && !changed) {
            /* The live loop from the frame before; turn instead of wrapping. */
            u64 end = (u64)patch_loop_window[AUDIO_CHANNELS + c] << ROW_TO_Q32;
            u64 next = *playhead(c) + ((u64)(s64)patch_grain_steps[c] << STEP_TO_Q32);
            if (next + (1ull << 32) < end) continue;
            u64 start = end - ((u64)patch_loop_window[c] << ROW_TO_Q32);
            /* Past the last frame the reads reach the zeros after the sample: turn on it. */
            u64 last = (u64)((*row(ROW_N, c) >> POSITION_SHIFT) - 1u) << 32;
            if (end > last) end = last > start ? last : start;
            if (next >= end && next - end <= end - start) {
                todo |= bit; target |= (~flipped & bit); turns |= bit; turn_at[c] = 2 * end - next;
            }
        }
    }
    hot.cv_high = (u8)high_now;
    /* A Stereo/Right side does what its master does. */
    for (u32 m = t->lanes; m; m &= m - 1u) {
        u32 c = (u32)__builtin_ctz(m), lead = t->leader[c];
        if (lead == c) continue;
        u32 bit = 1u << c, from = 1u << lead;
        if (todo & from) { todo |= bit; target = (target & ~bit) | ((target & from) ? bit : 0); }
    }
    for (u32 m = todo & (target ^ flipped); m; m &= m - 1u) {
        u32 c = (u32)__builtin_ctz(m), bit = 1u << c, lead = t->lanes & bit ? t->leader[c] : c;
        /* Back to the published rows needs no copy; to the other, its copy. */
        u32 delta = 0;
        if (!(flipped & bit)) {
            capture(c);
            if (!(delta = delta_for(&t->copies[c], rows[c].base[ROW_P]))) continue;
        }
        flipped ^= bit;
        if (!(rises & (1u << lead)) || !(t->lanes & bit)) {
            /* Mid-note: the same audio in the other copy is frames - 1 - p. */
            u64 step = (u64)(s64)patch_grain_steps[c] << STEP_TO_Q32;
            /* A turn lands on the reflected position after this frame's step. */
            u64 p = turns & (1u << lead) ? turn_at[lead] + step : *playhead(c);
            u64 last = (u64)((rows[c].base[ROW_N] >> POSITION_SHIFT) - 1u) << 32;
            *playhead(c) = p <= last ? last - p : 0;
        }
        show(c, (flipped >> c) & 1u, delta);
    }
    hot.flipped = (u8)flipped;
    struct fast_state *f = &direction_fast_state;
    high_now = hot.cv_high;
    for (u32 c = 0; c < PRESET_CHANNELS; ++c) {
        u32 high = (high_now >> c) & 1u, cv = (t->lanes >> c) & 1u && t->leader[c] == c && t->input[c] >= 0;
        f->cv_above[c] = (s16)(!cv ? CV_NEVER : high ? CV_LOW - 1 : CV_HIGH);
        f->cv_high[c] = (u16)(cv && high ? 0xffffu : 0u);
        f->flipped[c] = (flipped >> c) & 1u ? ~0u : 0u;
        f->shown_pcm[c] = rows[c].shown[ROW_P];
    }
    f->seen = &t->fast;
}

/* ---- foreground ---- */

/* A reversed copy of each channel of a sample, as stock Reverse makes them:
 * the whole guarded buffer backwards. Null when the heap is short. */
u32 sample_build_reverse(u8 *sample)
{
    u32 frames = REG32((u32)sample + SAMPLE_FRAMES), sides = REG32((u32)sample + SAMPLE_CHANNELS) == 2 ? 2u : 1u;
    u32 bytes = (frames + SAMPLE_PADDING_FRAMES) * FRAME_BYTES;
    for (u32 side = 0; side < sides; ++side) {
        u32 at = (u32)sample + SAMPLE_BUFFER_0 + (2u + side) * 4u, from = REG32((u32)sample + SAMPLE_BUFFER_0 + side * 4u);
        if (REG32(at) || !from) continue;
        u32 *copy = malloc(bytes);
        if (!copy) return 0;
        if ((u32)copy + bytes > HEAP_ALLOCATION_END_LIMIT) { free(copy); return 0; }
        const u32 *source = (const u32 *)from;
        for (u32 i = 0, words = bytes / FRAME_BYTES; i < words; ++i) copy[words - 1u - i] = source[i];
        REG32(at) = (u32)copy;
    }
    return 1;
}

static u32 controlled(u32 c)
{
    const u8 *d = settings(c);
    return ((d[0] & DIRECTION_PING_PONG) || d[1]) && !timelock_wanted(c) && grain_playing_channel() != c;
}

static void lane_build(struct table *out, u32 c, u32 leader, u32 side_of_pair)
{
    const u8 *d = settings(leader), *record = channel_record(c);
    struct copies *k = &out->copies[c];
    s32 input = d[1] ? eq_cv_input((s32)d[1] + EQ_CV_SOURCE_OFF, leader) : -1;
    out->lanes |= (u8)(1u << c);
    out->flags[c] = (u8)(d[0] | DIRECTION_ON);
    out->leader[c] = (u8)leader;
    out->input[c] = (signed char)input;
    if (leader == c) {
        out->fast.leader[c] = 0xffffu;
        out->fast.ping_pong[c] = d[0] & DIRECTION_PING_PONG ? 0xffffu : 0u;
        if (input >= 0) { out->fast.cv_byte[2 * c] = (u8)(2 * input); out->fast.cv_byte[2 * c + 1] = (u8)(2 * input + 1); }
    }
    u32 reversed = record[CHANNEL_REVERSE] ? 2u : 0u;
    for (u32 z = 0; z < ZONES; ++z) {
        const u8 *zone = zone_record(c, z);
        u8 *sample = (u8 *)(zone[0] ? ready_sample(c, z) : 0);
        if (!sample) continue;
        u32 side = side_of_pair < 2 ? side_of_pair : zone[ZONE_SIDE] & 1u;
        if (!REG32((u32)sample + SAMPLE_BUFFER_0 + (2u + side) * 4u)) sample_build_reverse(sample);
        u32 base = REG32((u32)sample + SAMPLE_BUFFER_0 + (reversed + side) * 4u);
        u32 other = REG32((u32)sample + SAMPLE_BUFFER_0 + ((reversed ^ 2u) + side) * 4u);
        if (!base || !other) continue;
        k->base_pcm[z] = ((base + SAMPLE_GUARD_FRAMES * FRAME_BYTES) << PCM_ROW_PER_BYTE_SHIFT) - PCM_ROW_LEAD;
        k->delta[z] = (other - base) << PCM_ROW_PER_BYTE_SHIFT;
    }
}

static void panel_foreground(void);
void direction_foreground(void)
{
    panel_foreground();
    struct table next;
    memset(&next, 0, sizeof(next));
    u32 any = 0;
    for (u32 c = 0; c < PRESET_CHANNELS; ++c) {
        if (channel_record(c)[CHANNEL_MODE] == CHANNEL_MODE_STEREO_RIGHT || !controlled(c)) continue;
        u32 pair = c + 1 < PRESET_CHANNELS && channel_record(c + 1)[CHANNEL_MODE] == CHANNEL_MODE_STEREO_RIGHT;
        lane_build(&next, c, c, pair ? 0u : 2u);
        if (pair) lane_build(&next, c + 1, c, 1u);
        any = 1;
    }
    any |= hot.flipped;
    u32 spare = live ^ 1u;
    if (memcmp(&next, &tables[live], sizeof(next))) {
        tables[spare] = next;
        MEMORY_BARRIER();
        live = spare;
    }
    direction_fast_live = &tables[live].fast;
    void (*hook)(void) = any ? direction_fast : 0;
    if (patch_direction_hook != hook) { MEMORY_BARRIER(); patch_direction_hook = hook; }
}

void direction_init(void)
{
    memset(tables, 0, sizeof(tables));
    memset(&hot, 0, sizeof(hot));
    memset(rows, 0, sizeof(rows));
    live = 0;
}

/* ---- panel ---- */

void zone_editor_cycle_loop_mode(u32 *editor, u32 argument);
void zone_editor_playback_parameter_adjust(u32 *editor, s32 delta);
void zone_editor_bit_parameter_adjust(u32 *editor, s32 delta);
char *ui_format_cv_input_selector(char *dest, const signed short *selector, s32 channel);
extern const char ui_bits_page_reverse_title_text[];

#define LOOP_BUTTON                 26u      /* FRONT_PANEL_BINDING_LOOP_MODE_RECORD */
#define PANEL_SHORT_RELEASE         0x08u    /* FRONT_PANEL_RECORD_SHORT_RELEASE_CALLBACK */
#define EDITOR_ADJUST_CALLBACK      0x08u    /* EDITOR_SELECTOR_ADJUST_CALLBACK */
#define EDITOR_OPERATION_CURSOR     0x6cu    /* ZONE_EDITOR_OPERATION_CURSOR: the value a popup shows */
#define EDITOR_BIT_SELECTOR         0xf8u    /* ZONE_EDITOR_BIT_PARAMETER_SELECTOR */
#define EDITOR_PLAYBACK_SELECTOR    0xfcu    /* ZONE_EDITOR_PLAYBACK_PARAMETER_SELECTOR */
#define BITS_FIELD_REVERSE          6u
#define PLAYBACK_FIELD_LOOP_MODE    8u
#define LOOP_OFF                    0u
#define LOOP_ON                     1u
#define LOOP_GATED                  2u
#define LOOP_PING_PONG              3u       /* the panel's fourth Loop Mode: On with the Ping-Pong flag */
#define REVERSE_ON                  1u
#define REVERSE_FIRST_INPUT         2u       /* Reverse's choices: Off, On, then the CV inputs from CV A */
#define REVERSE_CHOICES             (REVERSE_FIRST_INPUT + EQ_CV_SOURCE_MAX - EQ_CV_SOURCE_RELATIVE_FIRST + 1)
#define LABEL_BYTES                 8u

static u32 editor_word(u32 *editor, u32 offset) { return editor[offset / 4u]; }
static u32 selected(void) { return REG32(EQ_EDITOR + ZONE_EDITOR_SELECTED_CHANNEL) & 7u; }
static u8 *loop_mode(u32 c) { return channel_record(c) + CHANNEL_LOOP_MODE; }
static u32 ping_pong(u32 c) { return *loop_mode(c) == LOOP_ON && (settings(c)[0] & DIRECTION_PING_PONG); }
static u32 loop_choice(u32 c) { return ping_pong(c) ? LOOP_PING_PONG : *loop_mode(c); }

/* Loop button: Off, On, Gated, Ping-Pong. Stock steps the mode and publishes. */
static void loop_button(u32 *editor, u32 argument)
{
    u32 c = editor_word(editor, ZONE_EDITOR_SELECTED_CHANNEL) & 7u, choice = loop_choice(c);
    u8 *d = settings(c);
    d[0] &= (u8)~DIRECTION_PING_PONG;
    if (choice == LOOP_GATED) { *loop_mode(c) = LOOP_OFF; d[0] |= DIRECTION_PING_PONG; } /* steps to On */
    else if (choice == LOOP_PING_PONG) *loop_mode(c) = LOOP_GATED;                         /* steps to Off */
    zone_editor_cycle_loop_mode(editor, argument);
}

/* The Envelope page's Loop Mode field, with Ping-Pong after Gated. */
static void playback_adjust(u32 *editor, s32 delta)
{
    if (editor_word(editor, EDITOR_PLAYBACK_SELECTOR) != PLAYBACK_FIELD_LOOP_MODE || !delta) {
        zone_editor_playback_parameter_adjust(editor, delta);
        return;
    }
    u32 c = editor_word(editor, ZONE_EDITOR_SELECTED_CHANNEL) & 7u;
    s32 choice = (s32)loop_choice(c) + delta;
    choice = choice < (s32)LOOP_OFF ? (s32)LOOP_OFF : choice > (s32)LOOP_PING_PONG ? (s32)LOOP_PING_PONG : choice;
    u8 *d = settings(c);
    d[0] = (u8)(choice == LOOP_PING_PONG ? d[0] | DIRECTION_PING_PONG : d[0] & ~DIRECTION_PING_PONG);
    *loop_mode(c) = (u8)(choice == LOOP_PING_PONG ? LOOP_ON : (u32)choice);
    editor[EDITOR_OPERATION_CURSOR / 4u] = (u32)choice;
    preset_publish_selected_channel_and_linked_stereo(editor);
}

/* The Bits page's Reverse field: Off, On, then each CV input. Stock sets
 * Off and On, building the reversed copies. */
static u32 reverse_choice(u32 c)
{
    u32 input = settings(c)[1];
    return input ? input + EQ_CV_SOURCE_OFF - EQ_CV_SOURCE_RELATIVE_FIRST + REVERSE_FIRST_INPUT : channel_record(c)[CHANNEL_REVERSE];
}
static void bits_adjust(u32 *editor, s32 delta)
{
    if (editor_word(editor, EDITOR_BIT_SELECTOR) != BITS_FIELD_REVERSE || !delta) {
        zone_editor_bit_parameter_adjust(editor, delta);
        return;
    }
    u32 c = editor_word(editor, ZONE_EDITOR_SELECTED_CHANNEL) & 7u;
    s32 choice = (s32)reverse_choice(c) + delta;
    choice = choice < 0 ? 0 : choice >= (s32)REVERSE_CHOICES ? (s32)REVERSE_CHOICES - 1 : choice;
    u32 on = choice == REVERSE_ON;
    if (channel_record(c)[CHANNEL_REVERSE] != on) zone_editor_bit_parameter_adjust(editor, on ? 1 : -1);
    settings(c)[1] = (u8)(choice >= (s32)REVERSE_FIRST_INPUT ?
        choice - (s32)REVERSE_FIRST_INPUT + EQ_CV_SOURCE_RELATIVE_FIRST - EQ_CV_SOURCE_OFF : 0);
    editor[EDITOR_OPERATION_CURSOR / 4u] = (u32)choice;
}

/* Text for the stock Reverse and Loop Mode fields. */
static const char *label(u32 kind, const char *text, const char *title)
{
    static char name[LABEL_BYTES];
    u32 c = selected();
    if (kind == PATCH_LABEL_LOOP) return ping_pong(c) ? "Pong" : text; /* the column's width */
    if (kind == PATCH_LABEL_LOOP_POPUP) return ping_pong(c) ? "Ping-Pong" : text;
    if (kind == PATCH_LABEL_REVERSE_POPUP && title != ui_bits_page_reverse_title_text) return text;
    u32 input = settings(c)[1];
    if (!input) return text;
    signed short source = (signed short)(input + EQ_CV_SOURCE_OFF);
    ui_format_cv_input_selector(name, &source, (s32)c);
    return name;
}

/* The Sample and Loop pages' playhead marker: in the copy the page draws. */
static void waveform(u32 *arguments)
{
    u32 c = selected(), position = arguments[WAVEFORM_ARGUMENT_POSITION];
    const u8 *sample = (const u8 *)arguments[WAVEFORM_ARGUMENT_SAMPLE];
    if (!((hot.flipped >> c) & 1u) || !sample || position == POSITION_NONE) return;
    u32 frames = REG32((u32)sample + SAMPLE_FRAMES);
    if (position < frames) arguments[WAVEFORM_ARGUMENT_POSITION] = frames - 1u - position;
}

/* Take over the Loop button and the two fields' encoder from stock, which
 * binds them again on each page entry. */
static void panel_foreground(void)
{
    u32 button = FRONT_PANEL_STATE + LOOP_BUTTON * FRONT_PANEL_RECORD_SIZE + PANEL_SHORT_RELEASE;
    if (REG32(button) == (u32)zone_editor_cycle_loop_mode) REG32(button) = (u32)loop_button;
    u32 adjust = EQ_EDITOR + EDITOR_ADJUST_CALLBACK;
    if (REG32(adjust) == (u32)zone_editor_playback_parameter_adjust) REG32(adjust) = (u32)playback_adjust;
    else if (REG32(adjust) == (u32)zone_editor_bit_parameter_adjust) REG32(adjust) = (u32)bits_adjust;
    /* Another way to Off or Gated, or Reverse On (the knob, a remote edit), ends the setting. */
    for (u32 c = 0; c < PRESET_CHANNELS; ++c) {
        u8 *d = settings(c);
        if (*loop_mode(c) != LOOP_ON) d[0] &= (u8)~DIRECTION_PING_PONG;
        if (channel_record(c)[CHANNEL_REVERSE]) d[1] = 0;
    }
    patch_led_ping_pong = (u8)ping_pong(selected());
    patch_label_hook = label;
    patch_waveform_hook = waveform;
}

/* Remote edits: Ping-Pong 0/1 (On also sets Loop Mode On) and the Reverse
 * CV input (EQ_CV_SOURCE_OFF..EQ_CV_SOURCE_MAX; an input sets Reverse Off). */
static void publish(u32 c)
{
    u32 context[ZONE_EDITOR_CONTEXT_WORDS] = {0};
    context[ZONE_EDITOR_SELECTED_CHANNEL / 4] = c;
    preset_publish_selected_channel_and_linked_stereo(context);
}
s32 direction_get(u32 c, u32 field)
{
    return field == DIRECTION_FIELD_PING_PONG ? (s32)ping_pong(c) : (s32)settings(c)[1] + EQ_CV_SOURCE_OFF;
}
void direction_put(u32 c, u32 field, s32 value)
{
    u8 *d = settings(c);
    if (field == DIRECTION_FIELD_INPUT) {
        value = value < EQ_CV_SOURCE_OFF ? EQ_CV_SOURCE_OFF : value > EQ_CV_SOURCE_MAX ? EQ_CV_SOURCE_MAX : value;
        d[1] = (u8)(value - EQ_CV_SOURCE_OFF);
        if (d[1] && channel_record(c)[CHANNEL_REVERSE]) { channel_record(c)[CHANNEL_REVERSE] = 0; publish(c); }
        return;
    }
    d[0] = (u8)(value ? d[0] | DIRECTION_PING_PONG : d[0] & ~DIRECTION_PING_PONG);
    if (value && *loop_mode(c) != LOOP_ON) { *loop_mode(c) = LOOP_ON; publish(c); }
}
