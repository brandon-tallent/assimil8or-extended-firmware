/* The direction hook's every-frame check (direction.c). It runs inside the
 * renderer's NEON code, where an ARM read of NEON results stalls until the
 * NEON pipeline drains, so it tests all eight lanes in NEON and hands one
 * word to ARM. Only a frame where something may happen runs the full hook
 * in C: a note starting on a lane, a Reverse CV crossing its threshold, a
 * Ping-Pong voice within reach of its loop end, a flipped lane's rows
 * republished, or new settings.
 *
 * Called from patch_grain_capture_steps (grain.S) with d1 the frame's gate
 * bytes and q4/q5 the pitch steps. q2, q3 and q6-q12 are free there: the
 * stage loads them before reading them. */
.syntax unified
.cpu cortex-a8
.fpu neon
.arm

.equ EQ_CV_SAMPLES,          0x9ffffe50  @ 24 calibrated CV inputs, s16
.equ PLAYHEAD_VECTOR,        0x9ffff9c0  @ eight 64-bit playheads, frame in the high word
.equ RESOLVED_FRAMES_ROW,    0x9ffff5a0  @ frame count of each lane's sample, 1/32 frames
.equ RESOLVED_PCM_ROW,       0x9ffff5c0  @ each lane's PCM row
.equ LANES_LEADER,           16          @ struct fast_lanes
.equ LANES_CV_BYTE,          32
.equ STATE_CV_HIGH,          16          @ struct fast_state
.equ STATE_SHOWN_PCM,        32
.equ STATE_FLIPPED,          64
.equ STATE_SEEN,             96
.equ STATE_WARM,             100
.equ LOOP_ENDS,              32          @ patch_loop_window: eight lengths, then eight ends
#define CV_SAMPLES_LOW_BYTES 32  /* what one vtbl of four registers reaches */
.equ POSITION_SHIFT,         5           @ 1/32 frames
.equ STEP_FRAME_SHIFT,       25          @ a pitch step's whole frames
#define TURN_MARGIN_FRAMES 3     /* the full hook's next frame plus rounding */
.equ CACHE_LINE_BYTES,       64

.section .text.direction_audio, "ax"
.global direction_fast
direction_fast:
    ldr     r0, =direction_fast_live
    ldr     r1, =direction_fast_state
    ldr     r0, [r0]                        @ r0 = this table's lanes
    ldr     r2, [r1, #STATE_SEEN]
    cmp     r0, r2
    bne     direction_slow                  @ new settings

    @ Preload one line of the full hook's code, round it in turn.
    ldr     r2, [r1, #STATE_WARM]
    ldr     r3, =direction_code_start
    ldr     r12, =direction_code_end
    add     r3, r3, r2
    pld     [r3]
    add     r2, r2, #CACHE_LINE_BYTES
    add     r3, r3, #CACHE_LINE_BYTES
    cmp     r3, r12
    movhs   r2, #0
    str     r2, [r1, #STATE_WARM]

    @ Reverse CV: each leader's sample against its threshold, against the state kept.
    movw    r2, #:lower16:EQ_CV_SAMPLES
    movt    r2, #:upper16:EQ_CV_SAMPLES
    vld1.8  {d16-d19}, [r2]!
    vld1.8  {d20-d21}, [r2]
    add     r3, r0, #LANES_CV_BYTE
    vld1.8  {d22-d23}, [r3]
    vtbl.8  d24, {d16-d19}, d22
    vtbl.8  d25, {d16-d19}, d23
    vmov.i8 q3, #CV_SAMPLES_LOW_BYTES
    vsub.i8 q3, q11, q3
    vtbx.8  d24, {d20-d21}, d6
    vtbx.8  d25, {d20-d21}, d7              @ q12 = the eight samples
    vld1.16 {d4-d5}, [r1]
    vcgt.s16 q12, q12, q2                   @ above the threshold
    add     r3, r1, #STATE_CV_HIGH
    vld1.16 {d4-d5}, [r3]
    veor    q12, q12, q2                    @ q12 = events: lanes whose CV crossed

    @ Note starts on leaders; looping Ping-Pong leaders.
    adr     r3, lane_bits
    vld1.8  {d18}, [r3]
    vdup.8  d16, d1[0]                      @ not gate rise
    vdup.8  d17, d1[1]                      @ looping
    vtst.8  d16, d16, d18
    vtst.8  d17, d17, d18
    vmovl.s8 q10, d16
    vmovl.s8 q11, d17
    add     r3, r0, #LANES_LEADER
    vld1.16 {d6-d7}, [r3]
    vbic    q3, q3, q10
    vorr    q12, q12, q3                    @ + leaders whose note starts
    vld1.16 {d4-d5}, [r0]
    vand    q11, q11, q2                    @ q11 = looping Ping-Pong leaders

    @ Within reach of the loop end: frame + |step| + margin >= min(loop end, frames - 1).
    movw    r2, #:lower16:PLAYHEAD_VECTOR
    movt    r2, #:upper16:PLAYHEAD_VECTOR
    vld2.32 {d12-d15}, [r2]!                @ q7 = lanes 0-3 frames
    vld2.32 {d16-d19}, [r2]                 @ q9 = lanes 4-7 frames
    vabs.s32 q6, q4
    vabs.s32 q8, q5
    vshr.u32 q6, q6, #STEP_FRAME_SHIFT
    vshr.u32 q8, q8, #STEP_FRAME_SHIFT
    vadd.i32 q7, q7, q6
    vadd.i32 q9, q9, q8
    vmov.i32 q6, #TURN_MARGIN_FRAMES
    vadd.i32 q7, q7, q6
    vadd.i32 q9, q9, q6
    ldr     r2, =patch_loop_window + LOOP_ENDS
    vld1.32 {d4-d7}, [r2]
    vshr.u32 q2, q2, #POSITION_SHIFT
    vshr.u32 q3, q3, #POSITION_SHIFT
    movw    r2, #:lower16:RESOLVED_FRAMES_ROW
    movt    r2, #:upper16:RESOLVED_FRAMES_ROW
    vld1.32 {d16-d17}, [r2]!
    vld1.32 {d20-d21}, [r2]
    vshr.u32 q8, q8, #POSITION_SHIFT
    vshr.u32 q10, q10, #POSITION_SHIFT
    vmov.i32 q6, #1
    vsub.i32 q8, q8, q6
    vsub.i32 q10, q10, q6
    vmin.u32 q2, q2, q8
    vmin.u32 q3, q3, q10
    vcge.u32 q7, q7, q2
    vcge.u32 q9, q9, q3
    vmovn.i32 d12, q7
    vmovn.i32 d13, q9
    vand    q6, q6, q11
    vorr    q12, q12, q6                    @ + Ping-Pong voices near a turn

    @ Flipped lanes whose rows were republished.
    movw    r2, #:lower16:RESOLVED_PCM_ROW
    movt    r2, #:upper16:RESOLVED_PCM_ROW
    vld1.32 {d16-d19}, [r2]
    add     r3, r1, #STATE_SHOWN_PCM
    vld1.32 {d4-d7}, [r3]
    vceq.i32 q8, q8, q2
    vceq.i32 q9, q9, q3
    add     r3, r1, #STATE_FLIPPED
    vld1.32 {d4-d7}, [r3]
    vbic    q2, q2, q8
    vbic    q3, q3, q9
    vmovn.i32 d12, q2
    vmovn.i32 d13, q3
    vorr    q12, q12, q6

    @ Any lane: one word to ARM.
    vorr    d24, d24, d25
    vpmax.u16 d24, d24, d24
    vpmax.u16 d24, d24, d24
    vmov.32 r2, d24[0]
    cmp     r2, #0
    bne     direction_slow
    bx      lr

lane_bits:
    .byte 1, 2, 4, 8, 16, 32, 64, 128
.ltorg
