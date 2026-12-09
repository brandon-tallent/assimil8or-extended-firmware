#include "ext.h"

/* The sample service (CMD_SAMPLE_SERVICE): operations on samples for the
 * SEQ/OS sample sync (plans/a8-sample-sync.md). The first payload byte
 * names the operation.
 *
 * Snap: channel, zone, u32 base, s32 delta, u32 lower, u32 upper -> u32
 * position. The stock zero-crossing search the front panel runs on a
 * Start, End or loop edit: from base + delta in the edit's direction to
 * the first sample of the zone's side past a sign change beyond the
 * deadband, clamped to [lower, upper]. */

enum { SERVICE_SNAP = 1 };
#define SNAP_BYTES 19u

u32 preset_zone_snap_position_to_zero_crossing(u8 *zone, u32 base, s32 delta, u32 lower, u32 upper,
                                               u32 relative);

u32 sample_service_expected_bytes(const u8 *p, u32 bytes)
{
    if (!bytes) return 1u;
    return p[0] == SERVICE_SNAP ? SNAP_BYTES : ~0u;
}

u32 sample_service(const u8 *p, u8 *out, u32 *count)
{
    u32 channel = p[1], zone = p[2];
    if (channel >= PRESET_CHANNELS || zone >= ZONES) return BAD_RANGE;
    if (!ready_sample(channel, zone)) return BAD_STATE;
    u32 position = preset_zone_snap_position_to_zero_crossing(zone_record(channel, zone), get_u32(p + 3),
                                                              (s32)get_u32(p + 7), get_u32(p + 11),
                                                              get_u32(p + 15), 0u);
    put_u32(out, position);
    *count = 4u;
    return OK;
}
