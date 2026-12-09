/* Assimil8or extension image: stock model layout and entry points. The
 * offsets match PRESET_FORMAT.md. */
#ifndef EXT_H
#define EXT_H

#include "patch.h"
#include "eq.h"
#include "panel_page.h"

typedef unsigned long long u64;
typedef signed long long s64;

/* Working preset: WORKING_PRESET_STATE holds the library index in word 0
 * and the mutable model at +8. */
#define WORKING_PRESET_STATE      0x80114a5cu
#define PRESET_MODEL              (WORKING_PRESET_STATE + 8u)
#define PRESET_NAME_BYTES         12u
#define PRESET_CHANNELS_OFFSET    0x20u
#define PRESET_CHANNEL_BYTES      0x2c8u
#define PRESET_CHANNELS           8u
#define PRESET_RECORD_BYTES       (PRESET_CHANNELS_OFFSET + PRESET_CHANNELS * PRESET_CHANNEL_BYTES)
#define PRESET_LIBRARY_BASE       0x80116bccu /* record N at + N * PRESET_RECORD_BYTES */
#define PRESET_LIBRARY_FIRST      1u
#define PRESET_LIBRARY_LAST       199u
#define ZONES                     8u
#define ZONE_BYTES                0x4cu
#define ZONE_NAME_BYTES           0x30u
#define ZONE_SAMPLE_OBJECT        0x30u
#define ZONE_SIDE                 0x34u
#define ZONE_MIN_VOLTAGE          0x36u
#define ZONE_SAMPLE_START         0x38u
#define ZONE_SAMPLE_END           0x3cu
#define ZONE_LOOP_START           0x40u
#define ZONE_LOOP_LENGTH          0x44u
#define ZONE_PITCH_OFFSET         0x48u
#define ZONE_LEVEL_OFFSET         0x4au
#define ZONE_POSITION_UNBOUNDED   0x7fffffffu
#define ZONE_LOOP_LENGTH_SHIFT    5u    /* 1/32-frame units */
#define ZONE_LOOP_LENGTH_MIN      128u
#define ZONE_BALANCE_5V           0u
#define CHANNEL_MODE              0x264u
#define CHANNEL_MODE_MASTER       0u
#define CHANNEL_MODE_STEREO_RIGHT 2u
#define CHANNEL_MODE_CYCLE        3u
#define CHANNEL_LOOP_MODE         0x266u
#define CHANNEL_LOOP_ON           1u
#define CHANNEL_MIX_MOD           0x26cu
#define MOD_AMOUNT                2u    /* after the source in an assignment */
#define MOD_SOURCE_MIN            (-4)
#define MOD_SOURCE_MAX            23
#define MOD_AMOUNT_LIMIT          100

/* Runtime sample objects (SAMPLE_OBJECT_*): 32-bit frames per channel
 * buffer after a zeroed leading guard. */
#define SAMPLE_NAME_BYTES         0x30u /* the short name, at the object's start */
#define SAMPLE_PATH               SAMPLE_NAME_BYTES
#define SAMPLE_PATH_BYTES         128u
#define SAMPLE_FRAMES             0xb0u
#define SAMPLE_RATE               0xb4u
#define SAMPLE_CHANNELS           0xbcu
#define SAMPLE_LOAD_STATE         0xc0u
#define SAMPLE_LOAD_READY         2u
#define SAMPLE_BUFFER_0           0xc4u
#define SAMPLE_BUFFER_1           0xc8u /* buffers 2 and 3 follow: 0 and 1 reversed */
#define SAMPLE_GUARD_FRAMES       128u
/* The pool of sample objects; a free slot's name is empty. */
#define SAMPLE_POOL_FIRST_OBJECT  (0x800dee00u + 0xd8u)
#define SAMPLE_POOL_OBJECT_BYTES  0xd4u
#define SAMPLE_POOL_OBJECTS       1000u

#define ACTIVE_FOLDER_NAME        0x8022e6d4u
#define ACTIVE_FOLDER_BYTES       64u
#define SAMPLE_RUNTIME_OBJECT     0x80237e30u
#define SAMPLE_LOAD_PROGRESS      0x80096ae8u /* SAMPLE_LOAD_PROGRESS_CALLBACK_OBJECT */
/* A channel's voice: the software active bits and the engine's group masks. */
#define ACTIVE_PRESET_RUNTIME_STATE 0x800dea88u
#define RUNTIME_CHANNEL_ACTIVE_MASK 0x36cu
#define ENGINE_CHANNEL_GROUP_MASKS  0x9ffff7b0u

/* Front-panel Mute/Solo, one byte per channel in the runtime; not saved. */
#define CHANNEL_MIX_STATES        (SAMPLE_RUNTIME_OBJECT + 0x370u)
#define CHANNEL_MIX_STATE_SOLO    2u
#define SAMPLE_SERVICE_RESULT_ADDR (0x800dba88u + 0x135u)

/* The zone-editor context fields the stock publisher reads. */
#define ZONE_EDITOR_SELECTED_CHANNEL 0x5cu
#define ZONE_EDITOR_SELECTED_ZONE    0x60u
#define ZONE_EDITOR_CONTEXT_WORDS    (ZONE_EDITOR_SELECTED_ZONE / 4u + 1u)

/* Zone-selection sync (a double press on the Zones page): while its index is
 * not negative, Note On plays the editor's zone for the channel, a byte per
 * channel, instead of the note's own. */
#define SAMPLE_SERVICE_RECORD            0x800dba88u
#define ZONE_EDITOR_SELECTION_SYNC_INDEX (SAMPLE_SERVICE_RECORD + 0xbcu)
#define ZONE_EDITOR_CHANNEL_ZONES        (SAMPLE_SERVICE_RECORD + 0x18b9u)

/* Chop scratch (ZONE_CHOP_ANALYSIS_STATE). */
#define ZONE_CHOP_ANALYSIS_STATE  0x8023b588u
#define ZONE_CHOP_BOUNDARIES      0x300u
#define ZONE_CHOP_MAX_PIECES      8u
#define ZONE_CHOP_MODE_BUFFER_0   0u
#define ZONE_CHOP_MODE_STEREO     2u

/* FatFs directory scan (DIR and FILINFO with a caller long-name buffer). */
#define DIR_BYTES                 0x40u
#define FILINFO_BYTES             0x20u
#define FILINFO_SIZE              0x00u
#define FILINFO_ATTRIBUTE         0x08u
#define FILINFO_SHORT_NAME        0x09u
#define FILINFO_LONG_NAME         0x18u
#define FILINFO_LONG_NAME_BYTES   0x1cu
#define LONG_NAME_BYTES           256u
#define ATTRIBUTE_DIRECTORY       0x10u
#define ATTRIBUTE_HIDDEN          0x02u

void preset_publish_selected_channel_and_linked_stereo(void *context);
void sample_runtime_rebuild_from_model_and_publish_channels(void *runtime, void *model);
void preset_sync_stereo_right_channel(void *model, u32 channel, u32 zone);
void channel_mix_rebuild_masks_and_publish(void *runtime);
void engine_channel_voice_flag_clear_grouped_and_notify(u32 channel);
void preset_channel_balance_zone_voltages(void *zones, u32 mode);
void preset_zone_initialize_empty(void *zone);
void sample_object_release_and_clear_identity(void *object);
u32 preset_load_missing_sample_data(void *model, void *progress, u32 channel, u32 leds, const char *prefix);
void sample_name_store_48(char *name, const char *source);
void sample_object_rebase_to_active_folder(void *object);
void zone_chop_detect_transients(void *state, void *sample, u32 mode, u32 pieces);
u32 preset_save_library_index_schedule_yaml_write(void *holder, u32 index, void *model);
u32 preset_working_model_differs_from_library(void *holder);
int resource_directory_open_for_scan(void *dir, const char *path);
int resource_directory_read_next_file_info(void *dir, void *info);
int resource_seek_absolute(FIL *file, u32 offset);
u32 strlen(const char *text);
int strcmp(const char *a, const char *b);
int tolower(int character);
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, u32 bytes);

static inline u8 *channel_record(u32 channel)
{
    return (u8 *)PRESET_MODEL + PRESET_CHANNELS_OFFSET + channel * PRESET_CHANNEL_BYTES;
}
static inline u8 *zone_record(u32 channel, u32 zone) { return channel_record(channel) + zone * ZONE_BYTES; }
/* The zone's sample object once its audio is decoded, else null. */
static inline const u8 *ready_sample(u32 channel, u32 zone)
{
    const u8 *sample = (const u8 *)REG32((u32)zone_record(channel, zone) + ZONE_SAMPLE_OBJECT);
    return sample && BYTE((u32)sample + SAMPLE_LOAD_STATE) == SAMPLE_LOAD_READY ? sample : 0;
}
static inline void put_u16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

/* folder.c: the browsed folder (the active folder until another is
 * opened), its listing, and Save's copy of samples chosen elsewhere. */
#define PATH_BYTES                (4u + ACTIVE_FOLDER_BYTES + ZONE_NAME_BYTES)
#define BROWSE_PATH_BYTES         61u /* the stock loader's folder prefix holds "1:/" and 60 characters */
#define BROWSE_PREFIX_BYTES       (3u + ACTIVE_FOLDER_BYTES)
#define BROWSE_REQUEST            0xffffu /* in List folder's first index: an Open folder request */
#define BROWSE_NAME_MAX           (REQUEST_BYTES - 3u)
enum { BROWSE_STAY, BROWSE_HOME, BROWSE_ROOT, BROWSE_ENTER, BROWSE_UP, BROWSE_FIND, BROWSE_GO };
#define FOLDER_ENTRY_IS_FOLDER    0xffu /* an entry's channel count */
#define FILE_CHUNK_BYTES          4096u
#define FILE_COLUMN_BYTES         (16u * FILE_CHUNK_BYTES) /* the most a file-peaks column reads */
#define FILE_FRAME_BYTES_MAX      8u /* stereo, 32-bit */
#define COPY_MORE                 0x100u
extern u8 file_chunk[FILE_CHUNK_BYTES]; /* peaks.c: scratch for whoever holds storage */
struct wav_info { u32 frames, rate, data_offset; u8 channels, bytes_per_sample; };
int wav_read_info(FIL *file, struct wav_info *info);
void folder_init(void);
void folder_changed(void);
void card_cache_begin(void);
void card_cache_end(void);
u32 folder_list(u32 first, u32 limit, u8 *out, u32 room);
u32 folder_browse(const u8 *p, u32 bytes, u8 *out, u32 *count);
u32 folder_path(char *path, const u8 *name, u32 bytes);
u32 browse_path(char *path, const u8 *name, u32 bytes);
u32 browse_source(const u8 *name, u32 bytes, char *prefix, char *path);
u32 externals_copy_step(void);

/* editor.c: one zone's sample object record (14 bytes). */
u32 sample_info(const u8 *p, u8 *out, u32 *count);
u32 active_zones(u32 channel);
u32 zone_assign(u32 channel, u32 zone, const char *name, int take, const char *prefix, const char *path, u32 *frames);
u32 zone_remove(u32 channel, u32 zone);
/* editor.c: channel/zone EQ (src/eq.h). Record r is channel r / EQ_SLOTS,
 * slot r % EQ_SLOTS: zones 0-7, then EQ_SLOT_CHANNEL for the channel. */
#define EQ_SLOTS                  (ZONES + 1u)
#define EQ_SLOT_CHANNEL           ZONES
#define EQ_RECORDS                (PRESET_CHANNELS * EQ_SLOTS)
#define EQ_RECORD_BYTES           33u
/* The filter's records run as the EQ's: u8 type, u16 cutoff, u8 resonance,
 * u8 extra, u8 own filter, 4 x s8 CV source, 4 x s8 CV amount (cutoff,
 * resonance, extra, type), s16 the Stereo/Right side's cutoff offset. */
#define FILTER_RECORD_BYTES       16u
void eq_record(u32 index, u8 *out);

/* grains.c: grain mode for one channel or stereo pair, playing the
 * settings of patch.h. grain_request is the panel interrupt's way to set a
 * field, or past GRAIN_REQUEST_ROUTE a route's source (even) or amount (odd).
 * grain_set takes a Set parameter's number past the first: a field's own in
 * wire order up to Scan, or one of those below (Slide, the routes and Skew
 * follow the resample parameters). */
#define GRAIN_REQUEST_ROUTE       32u
#define GRAIN_SET_STATUS          10u
#define GRAIN_SET_VIEW            11u
#define GRAIN_SET_SLIDE           17u
#define GRAIN_SET_ROUTE           18u /* a source and an amount for each route */
#define GRAIN_SET_ROUTES          (GRAIN_SET_ROUTE + 2u * GRAIN_ROUTES)
#define GRAIN_SET_SKEW            (GRAIN_SET_ROUTES + 1u)
/* A route's field, and the span of it that five volts sweep at +1.00; a
 * zero span is five octaves. */
struct grain_route { u8 field; u16 span; };
extern const struct grain_route grain_routes[GRAIN_ROUTES];
u32 grain_set(u32 channel, u32 field, s32 value, u8 *out, u32 *count);
u32 grain_crc(void);
void grain_request(u32 channel, u32 field, s32 value);
s32 grain_value(u32 channel, u32 field);
s32 grain_target(u32 channel, u32 field);  /* grain_value, or the edit still waiting */
s32 grain_low(u32 field);
s32 grain_high(u32 field);
u32 grain_revision(void);
u32 grain_ratio_q16(s32 cents);
/* The audio interrupt's hook, installed while grain mode or an audition is on. */
void audio_hook_update(void);
/* The stock voice: its playhead's frame within the sample it plays, and its
 * envelope. */
#define PLAYHEAD_FRAME_BASE    0x9ffff9c4u /* ENGINE_CHANNEL_PLAYHEAD_FRAME_BASE */
#define PLAYHEAD_FRAME_STRIDE  8u
#define LEVEL_WORD_BASE        0x9ffffce0u /* ENGINE_CHANNEL_LEVEL_WORD_BASE: full at 7fffffffh */
#define LEVEL_WORD_STRIDE      4u
#define LEVEL_SILENT           0x8000      /* MIDI_DYNAMIC_VOICE_LEVEL_LIMIT: the stock test for a free voice */
/* audition.c: one pass of a zone for the sample browser. */
void audition_init(void);
u32 audition_arm(u32 channel, u32 zone);
void audition_disarm(u32 channel); /* PRESET_CHANNELS: whichever is armed */
int audition_armed(void);
void audition_frame(s32 *mix, const s32 *steps);
void audition_foreground(void);
/* editor.c: end the channel's voice. */
void channel_stop(u32 channel);
/* grain_page.c: the module's Grain page. */
extern const struct panel_page grain_page;
void grains_foreground(void);
void grains_init(void);
/* Extras follow stock record copies (records.c); counts copies into the working preset. */
void records_init(void);
extern u32 records_copied_count;
void filter_record(u32 index, u8 *out);
void filter_page_init(void);
void timelock_page_init(void); /* timelock_page.c: the Time Lock page, after Pitch */
void poly_page_init(void);     /* poly_page.c: the Poly page, after Zones */
void load_meter_init(void);    /* load_meter.c: the load readout on Utilities */
void filter_page_foreground(void);

/* hits.c: Time Lock's hit detector, one job at a time, in steps, in the
 * foreground. A position is a sample frame. */
#define HIT_FLAG                  0x80000000u /* the position starts a slice; the others are rises */
void hits_begin(const s32 *left, const s32 *right, u32 frames, u32 rate);
int hits_step(void);
u32 hits_take(u32 *out, u32 room, u32 *analysed);
/* slice_maps.c: each played sample's hits, found in the foreground; a
 * sample's positions once they are ready, else null. */
void slice_maps_foreground(void);
const u32 *slice_map_find(const u8 *sample, u32 *count, u32 *analysed);
/* timelock.c: Time Lock playback, from the audio hook. */
void timelock_frame(s32 *mix, const s32 *steps);
void timelock_foreground(void);
void timelock_init(void);
int timelock_active(void);
int timelock_wanted(u32 channel);
/* A channel's tempo for a zone, as the Time Lock page shows it: the
 * zone's Beats (guessed when Auto), the loop's own tempo, the tempo it plays
 * at (0 when a clock is not running), all BPM in tenths; whether it follows a
 * clock. */
struct timelock_tempo { u32 beats, own_bpm10, bpm10; u8 guessed, clock_live, clocked; };
void timelock_tempo(u32 channel, u32 zone, struct timelock_tempo *out);
u32 timelock_guess(const u8 *sample, u32 span, u32 rate);
u32 timelock_set(u32 channel, u32 zone, u32 field, s32 value, u8 *out, u32 *count);
u32 grain_playing_channel(void); /* grains.c: PRESET_CHANNELS and above when off */
u32 timelock_beat_q8(u32 channel); /* PRESET_CHANNELS: MIDI clock */

/* direction.c: Ping-Pong loops and Reverse under CV, a channel at a time.
 * Ping-Pong is a fourth Loop Mode and the CV inputs follow Off and On in
 * Reverse; each channel keeps a flags byte and the Reverse CV input + 4 in
 * the preset's extension bytes. */
#define DIRECTION_EXTRAS_OFFSET   (EXTRAS_EXTENSION_BYTES - 2u * PRESET_CHANNELS)
#define DIRECTION_ON              1u  /* a lane the hook looks after */
#define DIRECTION_PING_PONG       2u
enum { DIRECTION_FIELD_PING_PONG, DIRECTION_FIELD_INPUT, DIRECTION_FIELDS };
void direction_init(void);
void direction_foreground(void);
s32 direction_get(u32 channel, u32 field);
void direction_put(u32 channel, u32 field, s32 value);

/* direction.c: a sample's reversed copies, as stock Reverse makes them; 0 when the heap is short. */
u32 sample_build_reverse(u8 *sample);

/* voices.c: Poly, the voice pool. A channel's voice mode is a byte in the
 * preset's extension bytes, just before the direction bytes: one zone at a
 * time, Poly, or Key (key_notes.c). */
#define POLY_EXTRAS_OFFSET        (DIRECTION_EXTRAS_OFFSET - PRESET_CHANNELS)
enum { VOICES_ONE, VOICES_POLY, VOICES_KEY };
/* Key is built only with KEY_NOTES=1 (A8_KEY_NOTES=1 at build time); without
 * it a Key byte plays as Off and the highest mode is Poly. */
#ifndef KEY_NOTES
#define KEY_NOTES 0
#endif
#define VOICES_MODE_LAST (KEY_NOTES ? VOICES_KEY : VOICES_POLY)
u32 poly_get(u32 channel);
u32 voices_mode(u32 channel);
void poly_set(u32 channel, u32 mode);
/* The MIDI channels the note assignment listens on: 8 for the Multi ones, else 1. */
u32 voices_channels(void);
int voices_route(const u8 *message, u32 *channel, u32 *zone, s32 *note);
int pool_note(const u8 *message);
void voices_init(void);
void voices_foreground(void);
extern u32 voices_bank_cycles; /* how long the pool's kernel bank took to build */

/* key_notes.c: a channel set to Key plays the notes that arrive 8 MIDI
 * channels above its own into the sidechains only. */
#define KEY_CHANNEL_OFFSET        8u
extern volatile u8 key_only;   /* a bit a master channel: its voice plays a key note */
extern u8 key_channels;        /* a bit a master channel set to Key */
void key_notes_foreground(void);

/* resample.c: a channel's output recorded into one of its zones. */
u32 resample_arm(u32 channel, u32 zone, u32 value, u32 sequence, u8 *out, u32 *count);
u32 resample_set(u32 channel, u32 zone, u32 op, s32 value, u8 *out, u32 *count);
void resample_button(u32 channel);
void resample_saved(void);
void resample_foreground(void);
void resample_init(void);

/* stream.c */
#define EDIT_STREAM               0x3fu
void stream_request(u32 sequence, const u8 *p, u32 bytes);
void stream_foreground(void);
void stream_init(void);

/* sample_service.c */
u32 sample_service_expected_bytes(const u8 *p, u32 bytes);
u32 sample_service(const u8 *p, u8 *out, u32 *count);

/* peaks.c */
u32 zone_peaks(const u8 *p, u8 *out, u32 *count);
u32 file_peaks(const u8 *p, u32 bytes, u8 *out, u32 *count);

#endif
