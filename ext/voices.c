#include "ext.h"
#include "voices.h"
#include "timelock.h"

/* Poly: a channel set to Poly plays several of its zones at once. Eight
 * extra voices (lanes) serve every Poly channel; a stereo zone takes two.
 * The panel interrupt's note hook decides which notes the pool takes and
 * queues them; the audio interrupt (pool_frame, after the channel EQ)
 * starts at most one voice a frame, renders the lanes in the stock
 * arithmetic (voice_render.S) and hands the sum to the overlay, which adds
 * it to each channel after its EQ. A lane follows its channel's CV, envelope
 * rates and splice setting, and plays its own zone, pitch and velocity. */


/* Stock state the routing reads (constants.inc). */
#define ACTIVE_MIDI_SETUP_STATE 0x800dba50u /* byte 0: the note assignment */
#define MIDI_MANAGER_STATE      0x800db8b4u
#define MIDI_BASIC_CHANNEL      (MIDI_MANAGER_STATE + 0x40u)
#define MIDI_INDEX_BASE_KEY     (MIDI_MANAGER_STATE + 0x100u)
#define MIDI_VELOCITY_DEPTH     (MIDI_MANAGER_STATE + 0xfcu)
#define MIDI_SLOT_BEND          (MIDI_MANAGER_STATE + 0x6eu) /* + 16 a channel */
#define MIDI_SLOT_STRIDE        16u
#define MIDI_HOLD_SUSTAIN       (MIDI_MANAGER_STATE + 2u * 36u + 1u) /* + 2 a MIDI channel */
#define RUNTIME_CHANNEL_ZONE    (SAMPLE_RUNTIME_OBJECT + 0x294u) /* + channel: the zone it last published */
#define SP1200_NOTE_MAP         0x80096bc4u
#define SP1200_FIRST_NOTE       36u
#define SP1200_NOTES            32u
#define SP1200_CHANNEL_MASK     7u
#define SP1200_GROUP_SHIFT      4u
#define ENGINE_ACTIVE_MASK      0x9ffff7b8u /* ENGINE_CHANNEL_MASK_BASE + ENGINE_CHANNEL_ACTIVE_MASK_OFFSET */
#define RESOLVED_SAMPLE_END     0x9ffff580u /* the stock voice's zone in the low bits */
#define RESOLVED_ZONE_MASK      7u
#define GATE_DELAY_FRAMES       0x9fffeef8u /* the gate delay ring's distance, frames */
#define CHANNEL_ZONES_CV        0x260u
#define CHANNEL_ZONES_RT        0x262u
#define ZONES_CV_FIRST_SOURCE   (-3)
#define ZONES_RT_RANDOM         2u
#define ZONES_RT_ADVANCE        3u
#define CHANNEL_REVERSE         0x265u
#define CHANNEL_LOOP_MODE_GATED 2u
#define CHANNEL_AFC             0x269u
#define CHANNEL_PITCH           0x270u
#define CHANNEL_LEVEL           0x272u
#define CHANNEL_PLAY_MODE       0x280u
#define CHANNEL_LOOP_IS_END     0x267u
#define CHANNEL_LOOP_LENGTH_MOD 0x2c0u     /* modulation slot 15's source */
#define SAMPLE_RATE_OCTAVES     0xb8u
#define LEVEL_SILENT_TENTHS     (-900)
#define LEVEL_TOP_TENTHS        60
#define LEVEL_CODE_SCALE        68
#define LEVEL_CODE_BIAS         0x700f
#define LEVEL_CODE_SHIFT        7
#define VELOCITY_TOP            127u
#define VELOCITY_DEPTH_SHIFT    7u
#define CENTS_PER_NOTE          100
#define NOTE_ROOT               60
/* Note assignments (MIDI Setup), and their key layouts. */
enum { NOTES_DYNAMIC, NOTES_DYNAMIC_II, NOTES_CHROMA_8, NOTES_CHROMA_VZ, NOTES_CHROMA_KZ, NOTES_SP1200,
       NOTES_SP1200_X, NOTES_MULTI = 10, NOTES_MULTI_VZ, NOTES_MULTI_KZ, NOTES_NO_TRIGGER, NOTES_INDEXED_KZ };
#define KEY_BLOCK_FIRST         36
#define KEY_BLOCK_KEYS          8
#define KEY_BLOCK_LAST_BASE     (KEY_BLOCK_FIRST + 7 * KEY_BLOCK_KEYS)
#define CHROMA8_ROOT_POSITION   4
#define CHROMA8_FIRST_PITCH     (NOTE_ROOT - CHROMA8_ROOT_POSITION)
#define MULTI_KZ_FIRST_KEY      77
#define MULTI_KZ_TRANSPOSE      24
#define VELOCITY_ZONE_SHIFT     7
#define MIDI_NOTE_OFF           8u
#define MIDI_NOTE_ON            9u
#define MIDI_CONTROL            11u
#define CC_SUSTAIN              64u
#define CC_PEDAL_DOWN           64u
#define CC_ALL_SOUND_OFF        120u
#define CC_ALL_NOTES_OFF        123u

/* The stock rows, from a zone (zone_engine_publisher.asm, the loaded path). */
#define ROW_SHIFT               5u         /* 1/32 frame */
#define LOOP_START_MARGIN       4u         /* frames */
#define PCM_ROW_SHIFT           3u
#define PCM_ROW_LEAD            2032u      /* 63.5 frames */
#define LOOP_MODE_IS_END        1u
#define LOOP_MODE_NO_SOURCE     2u
#define LOOP_MODE_IS_END_FIXED  5u
#define MOD_SOURCE_OFF_BELOW    (-3)

#define REQUESTS                16u
#define POOL_WARM_LINES         8u         /* code and state lines preloaded a frame */
#define POOL_GROUP_LANES        4u         /* voice_render.S runs lanes four at a time */
#define POOL_GROUPS             (POOL_LANES / POOL_GROUP_LANES)
#define ALL_GROUPS              ((1u << POOL_GROUPS) - 1u)
#define STOCK_SPAN_BYTES        512u       /* 128 words */
#define KERNEL_LEAD_BYTES       256u       /* the stock span starts 64 frames before the position */
#define POOL_AUDIO              __attribute__((section(".text.pool_audio")))
/* What a start's descriptor is built from: the zone record from its sample
 * object to its level offset, the channel record from Reverse to Play Mode,
 * the Loop Length modulation source, and the playing side's zone side. */
#define ZONE_SOURCE_FIRST       ZONE_SAMPLE_OBJECT
#define ZONE_SOURCE_BYTES       (ZONE_BYTES - ZONE_SAMPLE_OBJECT)
#define CHANNEL_SOURCE_FIRST    CHANNEL_REVERSE
#define CHANNEL_SOURCE_BYTES    (CHANNEL_PLAY_MODE + 1u - CHANNEL_REVERSE)
#define START_WAIT_FRAMES       96u        /* the longest a start waits for the foreground's rebuild */
#define EQ_GLIDE_FRAMES         512u       /* eq.S: a new target glides over this many frames */
#define EQ_SECTIONS             5u
#define EQ_COEFFICIENTS         5u
#define FILTER_SMOOTHED_VECTORS 16u        /* filter.S: the coefficients and tap mixes it smooths */
#define FILTER_CURRENT_LP1      16u        /* then section 1's lowpass weight, then G1 K1 G2 K2 */
#define FILTER_CURRENT_BASES    17u
#define FILTER_STATE_WET        4u         /* the wet level, after the sections' states */
#define FILTER_WET_FULL         0x7fffffff
#define FADE_FRAMES             64
#define FADE_STEP               (0x7fffffff / FADE_FRAMES)
#define MASK                    0xffffffffu

/* A new voice is set up over two frames (LANE_PRIME, LANE_ARMED) and sounds in the third. */
enum { LANE_FREE, LANE_PRIME, LANE_ARMED, LANE_ON, LANE_TAKEN };
/* How a lane takes its zone's filter or EQ: glide to a republished one, start a voice on it,
 * or restart a voice on the one the lane holds. */
enum { ROWS_MOVED, ROWS_START, ROWS_KEPT };
#define REV_NONE                MASK       /* a lane that holds no zone's filter or EQ yet */
enum { REQUEST_START, REQUEST_RELEASE, REQUEST_PEDAL_UP, REQUEST_ALL_OFF };
/* A start the note hook found stale waits for the parts flagged in `stale`
 * (STALE_*) to pass the revisions it saw. */
enum { STALE_DESC, STALE_DESC_RIGHT, STALE_EQ, STALE_FILTER, STALE_FILTER_RIGHT, STALE_PARTS };
struct request { u8 kind, channel, zone, note, midi_channel, velocity, stale; s16 cents; u16 rev[STALE_PARTS]; u32 frame; };
struct lane {
    u8 state, record, zone, note, midi_channel, one_shot, release, pair;
    s16 cents, bend;
    s32 cents_base, rate_octaves;
    const u8 *sample;
    u32 age, eq_rev, filter_rev;
    u8 primed;                 /* its filter, EQ and gain were set the frame before it sounds */
};

u32 voices_bank_cycles;
static struct pool_lanes P;
/* What a voice start copies, by output channel and zone, built in the
 * foreground a zone a pass: the publisher's rows and the zone's constants. */
struct zone_desc {
    const u8 *sample;
    u32 start, end, loop, length, frames, base, buffer;
    s32 rate_octaves, cents, code_base;
    u8 valid, keep, loop_on, ungated, one_shot, side;
    u16 rev, loop_length_source;
    u8 zone_source[ZONE_SOURCE_BYTES], channel_source[CHANNEL_SOURCE_BYTES];
} __attribute__((aligned(CACHE_LINE_BYTES)));
static struct zone_desc descs[PRESET_CHANNELS][ZONES];
/* Each Poly zone's EQ, by master channel and zone, as eq_model.c builds a
 * channel's lane: the setting it came from, the CV-moved one, the lane's
 * mask and 25 coefficients. */
struct zone_eq { struct eq_value base, rendered; s32 mask, coefficient[EQ_SECTIONS][EQ_COEFFICIENTS]; u16 rev; };
static struct zone_eq zone_eqs[PRESET_CHANNELS][ZONES];
/* The pool's EQ: eq.S's groups, banks and glide steps, for lanes 0-3 and 4-7. */
static struct {
    struct eq_history_group state[POOL_GROUPS];
    struct eq_group target[POOL_GROUPS];
    s32 steps[POOL_GROUPS][EQ_SECTIONS][EQ_COEFFICIENTS][POOL_GROUP_LANES];
    u32 glide;
} E __attribute__((aligned(CACHE_LINE_BYTES)));
/* Each Poly zone's filter, by output channel and zone, as eq_model.c builds
 * a channel's lane (filter_pool_lane): the setting, the CV-moved one, the
 * published vectors. */
struct zone_filter { struct filter_value base, rendered; s32 row[FILTER_VECTORS]; u16 rev; };
static struct zone_filter zone_filters[PRESET_CHANNELS][ZONES];
/* The pool's filter: filter.S's published vectors, current values and states,
 * for lanes 0-3 and 4-7. */
static struct {
    s32 published[POOL_GROUPS][FILTER_VECTORS][POOL_GROUP_LANES];
    s32 current[POOL_GROUPS][FILTER_CURRENT_VECTORS][POOL_GROUP_LANES];
    s32 state[POOL_GROUPS][FILTER_STATE_VECTORS][POOL_GROUP_LANES];
} F __attribute__((aligned(CACHE_LINE_BYTES)));
static u32 desc_next;
static volatile u32 rebuild_first;       /* 1 + master channel * ZONES + zone: a stale zone the note hook found */
static volatile u32 republished;          /* counts the zones' filter and EQ republications */
static u32 republished_seen;
extern const u8 pool_code_start[], pool_code_end[];
static struct lane lanes[POOL_LANES];
static struct request requests[REQUESTS];
static volatile u32 request_write;
static u32 request_read, frame_now, ages, sum_live;
/* A bit a lane: those not free, those sounding, and those that rose this frame. */
static u32 live, sounding, rose;
static const u8 *warm_at;
static u32 warm_part;
_Static_assert(sizeof(struct pool_lanes) == 1280, "voice_render.S offsets");
#define CHECK(field, at) _Static_assert(__builtin_offsetof(struct pool_lanes, field) == at, "voice_render.S offset");
POOL_OFFSETS(CHECK)

static u8 *poly_bytes(void) { return patch_live.extension + POLY_EXTRAS_OFFSET; }
u32 poly_get(u32 c) { return c < PRESET_CHANNELS && poly_bytes()[c] == VOICES_POLY; }
u32 voices_mode(u32 c)
{
    u32 mode = c < PRESET_CHANNELS ? poly_bytes()[c] : VOICES_ONE;
    return mode <= VOICES_MODE_LAST ? mode : VOICES_ONE;
}
u32 voices_channels(void)
{
    u32 mode = BYTE(ACTIVE_MIDI_SETUP_STATE);
    return mode >= NOTES_MULTI && mode != NOTES_NO_TRIGGER ? PRESET_CHANNELS : 1u;
}
static int pair_of(u32 c)
{
    return c + 1u < PRESET_CHANNELS && channel_record(c + 1u)[CHANNEL_MODE] == CHANNEL_MODE_STEREO_RIGHT;
}

/* A zone's EQ setting: its own when it overrides, else its channel's. */
static const struct eq_value *eq_base(u32 c, u32 z)
{
    return eq_zones[c][z].override ? &eq_zones[c][z] : &eq_channels[c];
}
/* A zone's filter setting: its own when it overrides, else its channel's. */
static const struct filter_value *filter_base(u32 c, u32 z)
{
    return filter_zones[c][z].override ? &filter_zones[c][z] : &filter_channels[c];
}
/* Whether a descriptor was built from the zone and channel as they are. */
static int desc_current(const struct zone_desc *d, u32 c, u32 out, u32 z)
{
    const u8 *record = channel_record(c), *zone = zone_record(c, z);
    return d->side == zone_record(out, z)[ZONE_SIDE] && d->loop_length_source == get_u16(record + CHANNEL_LOOP_LENGTH_MOD) &&
           !memcmp(d->zone_source, zone + ZONE_SOURCE_FIRST, ZONE_SOURCE_BYTES) &&
           !memcmp(d->channel_source, record + CHANNEL_SOURCE_FIRST, CHANNEL_SOURCE_BYTES);
}

/* ---- panel interrupt: the note hook ---- */

static struct request *enqueue(u32 kind, u32 channel, u32 zone, u32 note, u32 midi_channel, u32 velocity, s32 cents)
{
    u32 at = request_write;
    if (at - request_read >= REQUESTS) return 0;
    struct request *r = &requests[at % REQUESTS];
    r->stale = 0;
    r->kind = (u8)kind; r->channel = (u8)channel; r->zone = (u8)zone; r->note = (u8)note;
    r->midi_channel = (u8)midi_channel; r->velocity = (u8)velocity; r->cents = (s16)cents; r->frame = frame_now;
    return r;
}
static void enqueued(void)
{
    MEMORY_BARRIER();
    request_write++;
}

/* Note On's channel, requested zone and playback note for each note
 * assignment, as midi_handle_note_on; 0 when the stock allocates voices. */
int voices_route(const u8 *m, u32 *channel, u32 *zone, s32 *note)
{
    u32 mode = BYTE(ACTIVE_MIDI_SETUP_STATE), midi_channel = m[0] & MIDI_CHANNEL_MASK;
    s32 n = m[1];
    s32 multi = (s32)midi_channel - (s32)BYTE(MIDI_BASIC_CHANNEL);
    switch (mode) {
    case NOTES_CHROMA_KZ: {
        if (n < KEY_BLOCK_FIRST) { *channel = 0; *zone = 0; *note = n + NOTE_ROOT - KEY_BLOCK_FIRST; return 1; }
        u32 c = n >= KEY_BLOCK_LAST_BASE ? 7u : (u32)(n - KEY_BLOCK_FIRST) / KEY_BLOCK_KEYS;
        s32 base = KEY_BLOCK_FIRST + (s32)c * KEY_BLOCK_KEYS, last = (s32)active_zones(c) - 1;
        if (last < 0) last = 0;
        *channel = c;
        if (n <= base + last) { *zone = (u32)(n - base); *note = NOTE_ROOT; }
        else { *zone = (u32)last; *note = n - (base + last) + NOTE_ROOT; }
        return 1;
    }
    case NOTES_CHROMA_8: case NOTES_CHROMA_VZ: {
        s32 r = n - CHROMA8_ROOT_POSITION, c = (r < 0 ? n + KEY_BLOCK_KEYS - 1 - CHROMA8_ROOT_POSITION : r) >> 3;
        c -= (KEY_BLOCK_FIRST - CHROMA8_ROOT_POSITION) / KEY_BLOCK_KEYS;
        c = c < 0 ? 0 : c > 7 ? 7 : c;
        if (n < KEY_BLOCK_FIRST + KEY_BLOCK_KEYS) *note = n + CHROMA8_FIRST_PITCH - KEY_BLOCK_FIRST;
        else if (n < KEY_BLOCK_LAST_BASE) *note = CHROMA8_FIRST_PITCH + (r & (KEY_BLOCK_KEYS - 1));
        else *note = n - (KEY_BLOCK_LAST_BASE - CHROMA8_FIRST_PITCH);
        *channel = (u32)c;
        *zone = mode == NOTES_CHROMA_VZ ? (active_zones((u32)c) * m[2]) >> VELOCITY_ZONE_SHIFT
                                        : BYTE(RUNTIME_CHANNEL_ZONE + (u32)c);
        return 1;
    }
    case NOTES_SP1200: case NOTES_SP1200_X: {
        if ((u32)(n - SP1200_FIRST_NOTE) >= SP1200_NOTES) return 0;
        u32 entry = BYTE(SP1200_NOTE_MAP + (u32)n - SP1200_FIRST_NOTE);
        *channel = entry & SP1200_CHANNEL_MASK;
        *zone = entry >> SP1200_GROUP_SHIFT;
        *note = NOTE_ROOT;
        return mode == NOTES_SP1200 || *zone < active_zones(*channel);
    }
    case NOTES_MULTI: case NOTES_MULTI_VZ: case NOTES_MULTI_KZ: case NOTES_INDEXED_KZ: {
        if ((u32)multi > 7u) return 0;
        *channel = (u32)multi;
        *note = n;
        if (mode == NOTES_INDEXED_KZ && (u32)(n - (s32)BYTE(MIDI_INDEX_BASE_KEY)) < ZONES) return 0;
        if (mode == NOTES_MULTI_VZ) *zone = (active_zones((u32)multi) * m[2]) >> VELOCITY_ZONE_SHIFT;
        else if (mode == NOTES_MULTI_KZ) {
            s32 last = (s32)active_zones((u32)multi) - 1;
            if (last < 0) last = 0;
            if (n < MULTI_KZ_FIRST_KEY) *zone = 0;
            else if (n <= MULTI_KZ_FIRST_KEY + last) { *zone = (u32)(n - MULTI_KZ_FIRST_KEY); *note = NOTE_ROOT; }
            else { *zone = (u32)last; *note = n - MULTI_KZ_TRANSPOSE; }
        }
        /* Stock reads the zone byte of runtime channel (MIDI channel & 7) here. */
        else *zone = BYTE(RUNTIME_CHANNEL_ZONE + (midi_channel & 7u));
        return 1;
    }
    }
    return 0; /* Dynamic, Dynamic II, No Trigger: the stock voice allocation */
}

static int lane_plays(u32 c, u32 z)
{
    for (u32 l = 0; l < POOL_LANES; ++l)
        if (lanes[l].state >= LANE_PRIME && lanes[l].state <= LANE_ON && lanes[l].record == c && lanes[l].zone == z) return 1;
    return 0;
}

/* Nonzero takes the message from the stock handlers. */
int pool_note(const u8 *m)
{
    u32 kind = m[0] >> MIDI_STATUS_NIBBLE_SHIFT, midi_channel = m[0] & MIDI_CHANNEL_MASK;
    if (kind == MIDI_CONTROL) {
        if (m[1] == CC_SUSTAIN && m[2] < CC_PEDAL_DOWN) { if (enqueue(REQUEST_PEDAL_UP, 0, 0, 0, midi_channel, 0, 0)) enqueued(); }
        if (m[1] == CC_ALL_SOUND_OFF || m[1] == CC_ALL_NOTES_OFF) { if (enqueue(REQUEST_ALL_OFF, 0, 0, 0, midi_channel, 0, 0)) enqueued(); }
        return 0;
    }
    if (kind == MIDI_NOTE_OFF || !m[2]) { if (enqueue(REQUEST_RELEASE, 0, 0, m[1], midi_channel, 0, 0)) enqueued(); return 0; }
    u32 c, zone; s32 note;
    if (!voices_route(m, &c, &zone, &note) || !poly_get(c) || channel_record(c)[CHANNEL_MODE] != CHANNEL_MODE_MASTER) return 0;
    u32 zones = active_zones(c);
    if (!zones) return 0;
    /* Zone choices the stock makes at the note (the Zones page's sync, Zones
     * CV, Zones RT Random and Advance) stay with the stock voice. */
    if ((s32)REG32(ZONE_EDITOR_SELECTION_SYNC_INDEX) >= 0) return 0;
    const u8 *record = channel_record(c);
    if (zones >= 2 && ((s16)get_u16(record + CHANNEL_ZONES_CV) >= ZONES_CV_FIRST_SOURCE ||
                       record[CHANNEL_ZONES_RT] == ZONES_RT_RANDOM || record[CHANNEL_ZONES_RT] == ZONES_RT_ADVANCE)) return 0;
    if (zone > zones - 1u) zone = zones - 1u;
    if (!lane_plays(c, zone)) {
        int idle = !((BYTE(ENGINE_ACTIVE_MASK) >> c) & 1u) && (s32)REG32(LEVEL_WORD_BASE + LEVEL_WORD_STRIDE * c) < LEVEL_SILENT;
        if (idle || (REG32(RESOLVED_SAMPLE_END + 4u * c) & RESOLVED_ZONE_MASK) == zone) return 0;
    }
    u32 depth = BYTE(MIDI_VELOCITY_DEPTH);
    u32 velocity = (VELOCITY_TOP - (((VELOCITY_TOP - m[2]) * depth) >> VELOCITY_DEPTH_SHIFT)) & BYTE_MASK;
    struct request *r = enqueue(REQUEST_START, c, zone, m[1], midi_channel, velocity, (note - NOTE_ROOT) * CENTS_PER_NOTE);
    if (!r) return 1;
    /* An edit since the zone's descriptor, filter or EQ was built holds the
     * start until the foreground has rebuilt them. */
    for (u32 side = 0; side <= (u32)pair_of(c); ++side) {
        const struct zone_desc *d = &descs[c + side][zone];
        r->rev[STALE_DESC + side] = d->rev;
        if (!desc_current(d, c, c + side, zone)) r->stale |= (u8)(1u << (STALE_DESC + side));
    }
    const struct zone_eq *e = &zone_eqs[c][zone];
    r->rev[STALE_EQ] = e->rev;
    if (memcmp(&e->base, eq_base(c, zone), sizeof(e->base))) r->stale |= 1u << STALE_EQ;
    /* The rows the start copies, asked for before the audio interrupt reads them. */
    for (u32 b = 0; b < sizeof(*e); b += CACHE_LINE_BYTES) __builtin_prefetch((const u8 *)e + b);
    for (u32 side = 0; side <= (u32)pair_of(c); ++side) {
        const struct zone_filter *f = &zone_filters[c + side][zone];
        for (u32 b = 0; b < sizeof(*f); b += CACHE_LINE_BYTES) __builtin_prefetch((const u8 *)f + b);
        r->rev[STALE_FILTER + side] = f->rev;
        if (memcmp(&f->base, filter_base(c, zone), sizeof(f->base))) r->stale |= (u8)(1u << (STALE_FILTER + side));
    }
    if (r->stale) rebuild_first = 1u + c * ZONES + zone;
    enqueued();
    return 1;
}

/* ---- audio interrupt ---- */

POOL_AUDIO static void gather_for(u32 l, u32 channel)
{
    for (u32 b = 0; b < 4u; ++b) P.gather[4u * l + b] = (u8)(4u * channel + b);
    for (u32 b = 0; b < 2u; ++b) P.gather16[2u * l + b] = (u8)(2u * channel + b);
}

POOL_AUDIO static s32 clamp_signed_min(s32 a, s32 b) { return a < b ? a : b; }

/* The lane's pitch word: the publisher's float product, plus the rate. */
POOL_AUDIO static s32 pitch_word(const struct lane *v)
{
    return pool_pitch_word(v->cents_base + v->cents + v->bend) + v->rate_octaves;
}

/* Zone z of master channel c played on channel `out`: the publisher's rows
 * for that zone, and its constants. 0 when the zone cannot play. */
POOL_AUDIO static u32 desc_build(struct zone_desc *d, u32 c, u32 out, u32 z)
{
    const u8 *record = channel_record(c), *zone = zone_record(c, z);
    const u8 *sample = ready_sample(c, z);
    memcpy(d->zone_source, zone + ZONE_SOURCE_FIRST, ZONE_SOURCE_BYTES);
    memcpy(d->channel_source, record + CHANNEL_SOURCE_FIRST, CHANNEL_SOURCE_BYTES);
    d->loop_length_source = (u16)get_u16(record + CHANNEL_LOOP_LENGTH_MOD);
    d->side = zone_record(out, z)[ZONE_SIDE];
    d->valid = 0;
    d->sample = sample;
    if (!sample) return 0;
    u32 side = zone_record(out, z)[ZONE_SIDE] + (record[CHANNEL_REVERSE] ? 2u : 0u);
    u32 buffer = side < 4u ? REG32((u32)sample + SAMPLE_BUFFER_0 + side * 4u) : 0;
    if (!buffer) return 0;
    s32 frames = (s32)REG32((u32)sample + SAMPLE_FRAMES);
    s32 start = (s32)get_u32(zone + ZONE_SAMPLE_START), end = (s32)get_u32(zone + ZONE_SAMPLE_END);
    s32 loop = (s32)get_u32(zone + ZONE_LOOP_START), length = (s32)get_u32(zone + ZONE_LOOP_LENGTH);
    s32 loop_start = clamp_signed_min(frames - (s32)LOOP_START_MARGIN, loop);
    if (loop_start < 0) loop_start = 0;
    u32 mode = (s16)get_u16(record + CHANNEL_LOOP_LENGTH_MOD) < MOD_SOURCE_OFF_BELOW ?
               (record[CHANNEL_LOOP_IS_END] ? LOOP_MODE_IS_END_FIXED : LOOP_MODE_NO_SOURCE) :
               (record[CHANNEL_LOOP_IS_END] ? LOOP_MODE_IS_END : 0u);
    d->start = (u32)clamp_signed_min(frames, start) << ROW_SHIFT;
    d->end = ((u32)clamp_signed_min(frames, end) << ROW_SHIFT) | z;
    d->loop = ((u32)loop_start << ROW_SHIFT) | mode;
    d->length = (u32)clamp_signed_min((s32)((u32)(frames - loop) << ROW_SHIFT), length);
    d->frames = (u32)frames << ROW_SHIFT;
    d->buffer = buffer;
    d->base = ((buffer + SAMPLE_GUARD_FRAMES * 4u) << PCM_ROW_SHIFT) - PCM_ROW_LEAD;
    d->rate_octaves = (s32)REG32((u32)sample + SAMPLE_RATE_OCTAVES);
    d->cents = (s16)get_u16(record + CHANNEL_PITCH) + (s16)get_u16(zone + ZONE_PITCH_OFFSET);
    s32 level = (s16)get_u16(record + CHANNEL_LEVEL) + (s16)get_u16(zone + ZONE_LEVEL_OFFSET);
    level = level < LEVEL_SILENT_TENTHS ? LEVEL_SILENT_TENTHS : level > LEVEL_TOP_TENTHS ? LEVEL_TOP_TENTHS : level;
    d->code_base = LEVEL_CODE_SCALE * level + LEVEL_CODE_BIAS;
    d->keep = record[CHANNEL_AFC] != 0;
    d->loop_on = record[CHANNEL_LOOP_MODE] != 0;
    d->ungated = record[CHANNEL_LOOP_MODE] != CHANNEL_LOOP_MODE_GATED;
    d->one_shot = record[CHANNEL_PLAY_MODE] != 0;
    d->valid = 1;
    return 1;
}

/* Fill lane l for the request, playing on channel `out`, from the zone's
 * descriptor, or built now when the foreground's is not for its sample. */
POOL_AUDIO static int lane_setup(u32 l, const struct request *q, u32 out, int restart)
{
    u32 c = q->channel, z = q->zone, side = out - c;
    struct zone_desc *d = &descs[out][z], built;
    int stale = ((q->stale >> (STALE_DESC + side)) & 1u) && d->rev == q->rev[STALE_DESC + side];
    if (stale || !d->valid || (u32)d->sample != REG32((u32)zone_record(c, z) + ZONE_SAMPLE_OBJECT)) {
        if (!desc_build(&built, c, out, z)) return 0;
        d = &built;
    }
    struct lane *v = &lanes[l];
    v->record = (u8)c; v->zone = (u8)z; v->note = q->note; v->midi_channel = q->midi_channel;
    v->one_shot = d->one_shot; v->release = 0; v->sample = d->sample;
    v->cents = q->cents; v->bend = (s16)get_u16((const u8 *)(MIDI_SLOT_BEND + MIDI_SLOT_STRIDE * c));
    v->cents_base = d->cents; v->rate_octaves = d->rate_octaves;
    P.word[l] = pitch_word(v);
    P.start[l] = d->start; P.end[l] = d->end; P.loop[l] = d->loop; P.length[l] = d->length;
    P.frames[l] = d->frames; P.base[l] = d->base;
    P.code[l] = (s16)((d->code_base * (s32)(q->velocity + 1u)) >> LEVEL_CODE_SHIFT);
    P.key[l] = P.held[l] = MASK;
    P.loop_on[l] = d->loop_on ? MASK : 0;
    P.ungated[l] = d->ungated ? MASK : 0;
    P.keep[l] = d->keep ? MASK : 0;
    P.ended[l] = 0;
    gather_for(l, out);
    if (!restart) {
        P.head[l] = 0; P.level[l] = 0;
        P.splice_guess[l] = P.splice_offset[l] = P.splice_last[l] = 0;
        v->age = ++ages;
        v->filter_rev = v->eq_rev = REV_NONE;
    }
    P.fading[l] = 0; P.fade[l] = 0x7fffffff;
    /* The PCM around the start, for the first frame's kernel. */
    const u8 *span = (const u8 *)(d->buffer + SAMPLE_GUARD_FRAMES * 4u + (d->start >> ROW_SHIFT) * 4u) - KERNEL_LEAD_BYTES;
    for (u32 b = 0; b <= STOCK_SPAN_BYTES; b += CACHE_LINE_BYTES) __builtin_prefetch(span + b);
    /* And the lane's lock and its zone's slices, which its first frame reads. */
    __builtin_prefetch(&timelock_locks[PRESET_CHANNELS + l]);
    __builtin_prefetch(&timelock_tables[timelock_live].zone[c][z]);
    v->state = LANE_ARMED;
    v->primed = 0;
    live |= 1u << l;
    return 1;
}

/* A few lines of the pool's code, lane state, descriptors, filter, EQ and
 * locks each frame, so the frame a voice starts in does not wait on memory
 * for them. */
POOL_AUDIO static void warm(void)
{
    static const struct { const u8 *from, *to; } parts[] = {
        { pool_code_start, pool_code_end },
        { (const u8 *)&P, (const u8 *)(&P + 1) },
        { (const u8 *)descs, (const u8 *)(&descs + 1) },
        { (const u8 *)&E, (const u8 *)(&E + 1) },
        { (const u8 *)&F, (const u8 *)(&F + 1) },
        { (const u8 *)lanes, (const u8 *)(&lanes + 1) },
        { (const u8 *)&timelock_locks[PRESET_CHANNELS], (const u8 *)&timelock_locks[TIMELOCK_LOCKS] },
    };
    const u8 *at = warm_at, *to = parts[warm_part].to;
    for (u32 n = 0; n < POOL_WARM_LINES; ++n) {
        if (at >= to) {
            warm_part = warm_part + 1u < sizeof(parts) / sizeof(parts[0]) ? warm_part + 1u : 0;
            at = parts[warm_part].from; to = parts[warm_part].to;
        }
        __builtin_prefetch(at);
        at += CACHE_LINE_BYTES;
    }
    warm_at = at;
}

/* Lane l's EQ target from its zone's; at a start also its coefficients
 * now and zero history, so the voice has its own EQ from the first frame;
 * otherwise the pool's EQ glides to it, as eq.S does on a new bank. */
POOL_AUDIO static void lane_eq(u32 l, u32 how)
{
    struct lane *v = &lanes[l];
    const struct zone_eq *e = &zone_eqs[v->record][v->zone];
    u32 g = l / POOL_GROUP_LANES, i = l % POOL_GROUP_LANES;
    /* The lane holds these coefficients, and no glide moves them: only the history starts again. */
    if (how == ROWS_KEPT && !E.glide) {
        for (u32 n = 0; n < EQ_SECTIONS; ++n)
            for (u32 k = 0; k < EQ_COEFFICIENTS; ++k) E.state[g].section[n].history[k][i] = 0;
        return;
    }
    v->eq_rev = e->rev;
    E.target[g].mask[i] = e->mask;
    for (u32 n = 0; n < EQ_SECTIONS; ++n)
        for (u32 k = 0; k < EQ_COEFFICIENTS; ++k) E.target[g].coefficient[n][k][i] = e->coefficient[n][k];
    if (how == ROWS_MOVED) { E.glide = EQ_GLIDE_FRAMES; return; }
    E.state[g].mask[i] = e->mask;
    for (u32 n = 0; n < EQ_SECTIONS; ++n)
        for (u32 k = 0; k < EQ_COEFFICIENTS; ++k) {
            E.state[g].section[n].coefficient[k][i] = e->coefficient[n][k];
            E.state[g].section[n].history[k][i] = 0;
            if (E.glide) E.steps[g][n][k][i] = 0;   /* eq.S reads the steps only while the group glides */
        }
}

/* Lane l's filter vectors from its zone's; at a start also its current
 * values and states, so the voice starts with its own filter (full wet, no
 * smoothing from the lane's previous voice); otherwise filter.S closes on
 * them as on a channel's republished bank. */
POOL_AUDIO static void lane_filter(u32 l, u32 how)
{
    struct lane *v = &lanes[l];
    u32 out = P.gather[4u * l] / 4u, g = l / POOL_GROUP_LANES, i = l % POOL_GROUP_LANES;
    const struct zone_filter *f = &zone_filters[out][v->zone];
    if (how != ROWS_KEPT) {
        v->filter_rev = f->rev;
        s32 (*pub)[POOL_GROUP_LANES] = F.published[g];
        for (u32 n = 0; n < FILTER_VECTORS; ++n) pub[n][i] = f->row[n];
        pub[FILTER_VECTOR_FLAGS][FILTER_FLAG_DYNAMIC] = 0;
        for (u32 k = 0; k < POOL_GROUP_LANES; ++k) pub[FILTER_VECTOR_FLAGS][FILTER_FLAG_DYNAMIC] |= pub[FILTER_VECTOR_DYNAMIC_MASK][k] != 0;
        if (how == ROWS_MOVED) return;
    }
    for (u32 n = 0; n < FILTER_SMOOTHED_VECTORS; ++n) F.current[g][n][i] = f->row[FILTER_VECTOR_SECTION_1 + n];
    F.current[g][FILTER_CURRENT_LP1][i] = f->row[FILTER_VECTOR_MIX_2_LP1];
    F.current[g][FILTER_CURRENT_BASES][i] = f->row[FILTER_VECTOR_G1];
    F.current[g][FILTER_CURRENT_BASES + 1u][i] = f->row[FILTER_VECTOR_K1];
    F.current[g][FILTER_CURRENT_BASES + 2u][i] = f->row[FILTER_VECTOR_G2];
    F.current[g][FILTER_CURRENT_BASES + 3u][i] = f->row[FILTER_VECTOR_K2];
    for (u32 n = 0; n < FILTER_STATE_VECTORS; ++n) F.state[g][n][i] = 0;
    F.state[g][FILTER_STATE_WET][i] = f->row[FILTER_VECTOR_MASK] ? FILTER_WET_FULL : 0;
}

/* Whether any lane of a group filters or still fades out. */
POOL_AUDIO static u32 filter_group_on(u32 g)
{
    u32 on = 0;
    for (u32 i = 0; i < POOL_GROUP_LANES; ++i) on |= (u32)F.published[g][FILTER_VECTOR_MASK][i] | (u32)F.state[g][FILTER_STATE_WET][i];
    return on;
}

_Static_assert(POOL_LANES == TIMELOCK_VOICES, "a Time Lock lock for each lane");

/* Time Lock on each voice, after its kernel and before its envelope, as
 * on a stock channel (timelock.c). A Stereo/Right lane moves with its
 * master's. The first lane turns each frame: the event budget runs out
 * over the frame's lanes, and a lane that always came last would wait. */
POOL_AUDIO static void pool_locks(void)
{
    static u32 first;
    first = (first + 1u) % POOL_LANES;
    timelock_voices_begin();
    /* A lane's lock starts the frame after its voice. */
    u32 run = sounding & ~rose;
    u32 turn = ((run >> first) | (run << (POOL_LANES - first))) & ((1u << POOL_LANES) - 1u);
    for (; turn; turn &= turn - 1u) {
        u32 l = (first + (u32)__builtin_ctz(turn)) % POOL_LANES;
        struct lane *v = &lanes[l];
        if (P.gather[4u * l] / 4u != v->record) continue;
        u32 partner = v->pair;
        int paired = partner < POOL_LANES;
        struct lock_target g = { (volatile u32 *)&P.head[l], paired ? (volatile u32 *)&P.head[partner] : 0,
                                 &P.sample[l], paired ? &P.sample[partner] : 0, P.step[l], v->record, v->zone };
        timelock_voice(l, &g, P.level[l]);
    }
}

POOL_AUDIO static void lane_stop(u32 l)
{
    lanes[l].state = LANE_FREE;
    P.active[l] = P.rise[l] = P.fading[l] = 0;
    live &= ~(1u << l);
    sounding &= ~(1u << l);
    timelock_voice_stop(l);
}

/* Start, or restart, the request's zone: 0 while it waits for a lane. */
POOL_AUDIO static int start(const struct request *q)
{
    u32 c = q->channel, pair = pair_of(c), want = pair ? 2u : 1u, found[2], n = 0;
    for (u32 l = 0; l < POOL_LANES && n < want; ++l)
        if (lanes[l].state >= LANE_PRIME && lanes[l].state <= LANE_ON && lanes[l].record == c && lanes[l].zone == q->zone)
            found[n++] = l;
    int restart = n == want;
    if (restart && pair && P.gather[4u * found[0]] != 4u * c) { u32 t = found[0]; found[0] = found[1]; found[1] = t; }
    if (!restart) {
        n = 0;
        for (u32 l = 0; l < POOL_LANES && n < want; ++l) if (lanes[l].state == LANE_FREE) found[n++] = l;
        if (n < want) {
            /* Take the oldest voice (and its partner) after a fade. */
            u32 oldest = POOL_LANES;
            for (u32 l = 0; l < POOL_LANES; ++l)
                if (lanes[l].state == LANE_TAKEN) return 0;
                else if (lanes[l].state == LANE_ON && (oldest == POOL_LANES || lanes[l].age < lanes[oldest].age)) oldest = l;
            if (oldest == POOL_LANES) return 0;
            for (u32 l = 0; l < POOL_LANES; ++l)
                if (lanes[l].state == LANE_ON && lanes[l].age == lanes[oldest].age) { lanes[l].state = LANE_TAKEN; P.fading[l] = MASK; }
            return 0;
        }
    }
    for (u32 s = 0; s < want; ++s)
        if (!lane_setup(found[s], q, c + s, restart)) { for (u32 t = 0; t <= s; ++t) lane_stop(found[t]); return 1; }
    if (pair) { lanes[found[0]].pair = (u8)found[1]; lanes[found[1]].pair = (u8)found[0]; lanes[found[1]].age = lanes[found[0]].age; }
    else lanes[found[0]].pair = (u8)POOL_LANES;
    /* A new voice's filter, EQ and gain next frame, and its sound the frame
     * after; a restarted one keeps sounding until its rise. */
    if (!restart) for (u32 s = 0; s < want; ++s) lanes[found[s]].state = LANE_PRIME;
    return 1;
}

POOL_AUDIO static void release(const struct request *q)
{
    int pedal = BYTE(MIDI_HOLD_SUSTAIN + 2u * q->midi_channel) != 0;
    for (u32 l = 0; l < POOL_LANES; ++l) {
        struct lane *v = &lanes[l];
        if (v->state == LANE_FREE || v->midi_channel != q->midi_channel) continue;
        if (q->kind == REQUEST_RELEASE && v->note == q->note && !v->one_shot) v->release = pedal ? 1u : 2u;
        if (q->kind == REQUEST_PEDAL_UP && !P.key[l]) v->release = 2u;
        if (q->kind == REQUEST_ALL_OFF) v->release = 2u;
    }
}

/* Whether the parts a stale start waits for have been rebuilt. */
POOL_AUDIO static int start_ready(const struct request *q)
{
    if (((q->stale >> STALE_DESC) & 1u) && descs[q->channel][q->zone].rev == q->rev[STALE_DESC]) return 0;
    if (((q->stale >> STALE_DESC_RIGHT) & 1u) && descs[q->channel + 1u][q->zone].rev == q->rev[STALE_DESC_RIGHT]) return 0;
    if (((q->stale >> STALE_FILTER) & 1u) && zone_filters[q->channel][q->zone].rev == q->rev[STALE_FILTER]) return 0;
    if (((q->stale >> STALE_FILTER_RIGHT) & 1u) && zone_filters[q->channel + 1u][q->zone].rev == q->rev[STALE_FILTER_RIGHT]) return 0;
    return !((q->stale >> STALE_EQ) & 1u) || zone_eqs[q->channel][q->zone].rev != q->rev[STALE_EQ];
}

POOL_AUDIO static void take_requests(void)
{
    u32 delay = BYTE(GATE_DELAY_FRAMES), started = 0;
    while (request_read != request_write) {
        const struct request *q = &requests[request_read % REQUESTS];
        if (frame_now - q->frame < delay) break;
        if (q->kind == REQUEST_START) {
            if (started || (!start_ready(q) && frame_now - q->frame < START_WAIT_FRAMES) || !start(q)) break;
            started = 1;
        } else release(q);
        request_read++;
    }
}

POOL_AUDIO static void pool_frame(s32 *sum)
{
    frame_now++;
    warm();
    /* Nothing sounds and no note waits. */
    if (!live && request_read == request_write) {
        republished_seen = republished;
        if (sum_live) { memset(sum, 0, AUDIO_CHANNELS * sizeof(s32)); sum_live = 0; }
        return;
    }
    pool_save_cv(P.cv);
    for (u32 m = rose; m; m &= m - 1u) P.rise[__builtin_ctz(m)] = 0;
    rose = 0;
    u32 gain = 0;
    for (u32 m = live; m; m &= m - 1u) {
        u32 l = (u32)__builtin_ctz(m);
        struct lane *v = &lanes[l];
        /* A release taken last frame applies now, as a note taken last frame starts now. */
        if (v->release) { P.key[l] = 0; if (v->release == 2u && !v->one_shot) P.held[l] = 0; v->release = 0; }
        if (v->state == LANE_PRIME) {
            lane_filter(l, ROWS_START); lane_eq(l, ROWS_START); pool_gain(&P);
            v->primed = 1; v->state = LANE_ARMED;
        } else if (v->state == LANE_ARMED || republished != republished_seen) {
            int filter_same = zone_filters[P.gather[4u * l] / 4u][v->zone].rev == v->filter_rev;
            int eq_same = zone_eqs[v->record][v->zone].rev == v->eq_rev;
            if (v->state != LANE_ARMED) {
                if (!filter_same) lane_filter(l, ROWS_MOVED);
                if (!eq_same) lane_eq(l, ROWS_MOVED);
            } else {
                v->state = LANE_ON; P.rise[l] = P.active[l] = MASK;
                rose |= 1u << l; sounding |= 1u << l;
                /* A restarted voice starts on its filter and EQ at its rise. */
                if (!v->primed) { lane_filter(l, filter_same ? ROWS_KEPT : ROWS_START); lane_eq(l, eq_same ? ROWS_KEPT : ROWS_START); gain = 1; }
                else { if (!filter_same) lane_filter(l, ROWS_START); if (!eq_same) lane_eq(l, ROWS_START); }
                v->primed = 0;
            }
        }
        if (REG32((u32)zone_record(v->record, v->zone) + ZONE_SAMPLE_OBJECT) != (u32)v->sample ||
            BYTE((u32)v->sample + SAMPLE_LOAD_STATE) != SAMPLE_LOAD_READY) { lane_stop(l); continue; }
        s16 bend = (s16)get_u16((const u8 *)(MIDI_SLOT_BEND + MIDI_SLOT_STRIDE * v->record));
        if (bend != v->bend) { v->bend = bend; P.word[l] = pitch_word(v); }
    }
    republished_seen = republished;
    take_requests();
    if (!sounding) {
        if (sum_live) { memset(sum, 0, AUDIO_CHANNELS * sizeof(s32)); sum_live = 0; }
        return;
    }
    u32 groups = 0;
    for (u32 g = 0; g < POOL_GROUPS; ++g) if ((sounding >> (g * POOL_GROUP_LANES)) & ((1u << POOL_GROUP_LANES) - 1u)) groups |= 1u << g;
    if (gain) pool_gain(&P);
    pool_channels(&P);
    if (groups == ALL_GROUPS) pool_lanes8(&P);
    else for (u32 g = 0; g < POOL_GROUPS; ++g) if ((groups >> g) & 1u) pool_lanes4(&P, g);
    pool_interpolate(&P);
    if (timelock_active()) pool_locks();
    if (groups == ALL_GROUPS) pool_finish8(&P);
    else for (u32 g = 0; g < POOL_GROUPS; ++g) if ((groups >> g) & 1u) pool_finish4(&P, g);
    /* Each lane's filter, then its zone EQ, as a stock voice's channel runs them. */
    for (u32 g = 0; g < POOL_GROUPS; ++g)
        if (((groups >> g) & 1u) && filter_group_on(g))
            patch_filter_lanes4(&P.out[g * POOL_GROUP_LANES], F.published[g], F.current[g], F.state[g]);
    for (u32 g = 0; g < POOL_GROUPS; ++g)
        if ((groups >> g) & 1u) pool_eq4(&P.out[g * POOL_GROUP_LANES], &E.state[g], &E.target[g], E.steps[g], E.glide);
    if (E.glide) E.glide--;
    memset(sum, 0, AUDIO_CHANNELS * sizeof(s32));
    for (u32 m = sounding; m; m &= m - 1u) {
        u32 l = (u32)__builtin_ctz(m);
        u32 out = P.gather[4u * l] / 4u;
        s32 total;
        __asm__("qadd %0, %1, %2" : "=r"(total) : "r"(sum[out]), "r"(P.out[l]));
        sum[out] = total;
        struct lane *v = &lanes[l];
        if (v->state == LANE_TAKEN) {
            if ((P.fade[l] -= FADE_STEP) <= 0) lane_stop(l);
        } else if ((!P.held[l] || P.ended[l]) && P.level[l] < LEVEL_SILENT) lane_stop(l);
    }
    sum_live = 1;
}

/* ---- foreground ---- */

static void stop_all(void)
{
    for (u32 l = 0; l < POOL_LANES; ++l) lane_stop(l);
    request_read = request_write;
}

/* Zone z of master channel c played on `out`: its descriptor and filter,
 * and on the master its EQ, rebuilt; each one's revision moves when it
 * changes. */
static void zone_rebuild(u32 c, u32 out, u32 z)
{
    struct zone_desc next;
    memset(&next, 0, sizeof(next));
    desc_build(&next, c, out, z);
    struct zone_desc *d = &descs[out][z];
    next.rev = d->rev;
    if (memcmp(&next, d, sizeof(next))) {
        next.rev = (u16)(d->rev + 1u);
        u32 irq = cpu_irq_save();
        *d = next;
        cpu_irq_restore(irq);
    }
    /* Filter and EQ are worked out again only when their setting changed or
     * a CV route moves them, as eq_model.c does for the channels. */
    struct zone_filter *f = &zone_filters[out][z];
    const struct filter_value *filter = filter_base(c, z);
    struct zone_filter next_filter;
    if (f->rev && !filter_modulated(filter) && !memcmp(filter, &f->base, sizeof(*filter))) goto eq;
    filter_pool_lane(filter, c, out != c, &next_filter.rendered, next_filter.row);
    if (memcmp(&next_filter.rendered, &f->rendered, sizeof(f->rendered)) || memcmp(filter, &f->base, sizeof(*filter))) {
        next_filter.base = *filter;
        next_filter.rev = (u16)(f->rev + 1u);
        u32 irq = cpu_irq_save();
        *f = next_filter;
        republished++;
        cpu_irq_restore(irq);
    }
eq:
    if (out != c) return;
    struct zone_eq *e = &zone_eqs[c][z];
    const struct eq_value *base = eq_base(c, z);
    if (e->rev && !eq_modulated(base) && !memcmp(base, &e->base, sizeof(*base))) return;
    struct eq_value wanted;
    eq_modulate(base, c, &wanted);
    wanted.override = 0;
    if (!memcmp(&wanted, &e->rendered, sizeof(wanted)) && !memcmp(base, &e->base, sizeof(*base))) return;
    struct zone_eq next_eq;
    next_eq.base = *base;
    next_eq.rendered = wanted;
    eq_coefficients(&wanted, next_eq.coefficient);
    next_eq.mask = wanted.on && (wanted.hpf || wanted.gain[0] || wanted.gain[1] || wanted.gain[2]) ? -1 : 0;
    next_eq.rev = (u16)(e->rev + 1u);
    u32 irq = cpu_irq_save();
    *e = next_eq;
    republished++;
    cpu_irq_restore(irq);
}

/* Descriptors, filters and EQ for the Poly channels and their partners: a
 * zone a stale start waits on first, then a zone a pass. */
static void descs_foreground(void)
{
    u32 first = rebuild_first;
    if (first) {
        rebuild_first = 0;
        u32 c = (first - 1u) / ZONES, z = (first - 1u) % ZONES;
        zone_rebuild(c, c, z);
        if (pair_of(c)) zone_rebuild(c, c + 1u, z);
    }
    u32 out = desc_next / ZONES, z = desc_next % ZONES;
    desc_next = (desc_next + 1u) % (PRESET_CHANNELS * ZONES);
    u32 c = out && channel_record(out)[CHANNEL_MODE] == CHANNEL_MODE_STEREO_RIGHT ? out - 1u : out;
    if (!poly_get(c) || channel_record(c)[CHANNEL_MODE] != CHANNEL_MODE_MASTER) return;
    zone_rebuild(c, out, z);
}

void voices_foreground(void)
{
    descs_foreground();
    u32 wanted = 0;
    for (u32 c = 0; c < PRESET_CHANNELS; ++c)
        if (poly_get(c) && channel_record(c)[CHANNEL_MODE] == CHANNEL_MODE_MASTER) {
            wanted = 1;
            if (!channel_record(c)[CHANNEL_REVERSE]) continue;
            for (u32 z = 0; z < ZONES; ++z) {
                u8 *sample = (u8 *)ready_sample(c, z);
                if (sample && !REG32((u32)sample + SAMPLE_BUFFER_0 + 2u * 4u)) sample_build_reverse(sample);
            }
        }
    if (wanted && !patch_voice_hook) {
        u32 irq = cpu_irq_save();
        stop_all();
        sum_live = 1;
        patch_voice_hook = pool_frame;
        cpu_irq_restore(irq);
    } else if (!wanted && patch_voice_hook) {
        u32 irq = cpu_irq_save();
        patch_voice_hook = 0;
        stop_all();
        cpu_irq_restore(irq);
    }
    key_notes_foreground();
}

void poly_set(u32 c, u32 mode)
{
    if (c < PRESET_CHANNELS) poly_bytes()[c] = (u8)(mode > VOICES_MODE_LAST ? VOICES_MODE_LAST : mode);
}

void voices_init(void)
{
    memset(&P, 0, sizeof(P));
    memset(lanes, 0, sizeof(lanes));
    memset(&E, 0, sizeof(E));
    memset(descs, 0, sizeof(descs));
    memset(zone_eqs, 0, sizeof(zone_eqs));
    memset(zone_filters, 0, sizeof(zone_filters));
    memset(&F, 0, sizeof(F));
    rebuild_first = 0;
    live = sounding = rose = 0;
    warm_at = pool_code_start; warm_part = 0;
    request_read = request_write = 0;
    pool_ended_rate(&P);
    voices_bank_cycles = pool_bank_build();
}
