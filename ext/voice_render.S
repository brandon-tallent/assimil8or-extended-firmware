/* The voice pool's renderer: eight extra voices in the stock renderer's
 * arithmetic (src/audio/frame_renderer.asm), lane for lane.
 *
 * pool_channels works out the eight channels' parts once a frame (pitch CV
 * and FM, envelope rates); pool_lanes4 runs a group of four lanes' pitch,
 * cutoff, playhead, loop and position stages; pool_interpolate the kernels;
 * pool_finish4 a group's Bits at full resolution, level, envelope, splice
 * smoothing and soft limit; pool_lanes8 and pool_finish8 the same for all
 * eight lanes when both groups have a voice; pool_eq4 a group's zone EQ.
 * pool_gain works out the lanes' gains when a note starts. Only groups with
 * a voice run. A lane uses its channel's CV routes, envelope rates and splice
 * setting, and its own zone, pitch, level and position. No Phase Mod,
 * Aliasing, Bits CV, AM or crossfade groups: those stages run as the stock
 * with them off.
 *
 * The kernel: steps up to 2 read one row of 32 taps from the derived bank
 * (voice_bank.c), the windowed short kernel of research/a8-short-kernel
 * (win32-p256-c32-1row). Steps above 2 run the stock convolution
 * (patch_convolve_channel) and its blend, bit for bit a stock voice.
 *
 * The callers are C built for general registers; these save d8-d15. */
.syntax unified
.cpu cortex-a8
.fpu neon
.arm
/* The section the pool keeps warm (voices.c). */
.section .text.pool_audio, "ax", %progbits
/* Constants are #defines: GAS misreads some .equ names in NEON immediates. */
.global pool_channels, pool_ended_rate, pool_gain, pool_lanes4, pool_lanes8, pool_interpolate
.global pool_finish4, pool_finish8, pool_eq4
.global pool_pitch_word, pool_save_cv

/* struct pool_lanes (voices.h) */
#define P_WORD 0
#define P_START 32
#define P_LOOP 64
#define P_LENGTH 96
#define P_END 128
#define P_FRAMES 160
#define P_BASE 192
#define P_HEAD 224
#define P_LEVEL 288
#define P_RISE 320
#define P_HELD 352
#define P_KEY 384
#define P_LOOP_ON 416
#define P_UNGATED 448
#define P_KEEP 480
#define P_ENDED 512
#define P_ACTIVE 544
#define P_CODE 576
#define P_GATHER 592
#define P_GATHER16 624
#define P_STEP 640
#define P_COORD 672
#define P_RESID 704
#define P_RECORD 736
#define P_WRAPPED 752
#define P_SAMPLE 784
#define P_OUT 816
#define P_SPLICE_GUESS 848
#define P_SPLICE_OFFSET 880
#define P_SPLICE_LAST 912
#define P_FADE 944
#define P_FADING 976
#define P_ATTACK 1008
#define P_DECAY 1040
#define P_ENDED_RATE 1072
#define P_CV 1088
#define P_GAIN 1136
#define P_CH_PITCH 1168
#define P_CH_LINEAR_FM 1200

/* The stock renderer's route tables (constants.inc AUDIO_RENDER_*). */
#define EXP_FM_ROUTE_A 0x9ffff8f0           /* then pitch CV, linear FM, each route A, B, depth */
#define ATTACK_ROUTE_A 0x9ffffc50
#define ATTACK_ROUTE_B_OFFSET 0x10
#define DECAY_ROUTE_A_OFFSET 0x20
#define DECAY_ROUTE_B_OFFSET 0x30
#define ATTACK_DEPTH_OFFSET 0x40
#define DECAY_DEPTH_OFFSET 0x50
#define ATTACK_BASE_OFFSET 0x60
#define DECAY_BASE_OFFSET 0x70
#define SPLICE_SMOOTH_BASE 0x9ffffd00      /* per channel, 0 or -1; also the soft limit's shift */
#define Q15_TABLE_BANK 0x9c000000

/* The stock stages' constants. */
#define PITCH_BIAS_A 0x68000000
#define PITCH_BIAS_B 0x84000000
#define PITCH_FRACTION_CLEAR 0xfc000000
#define EXP_POLY_SCALE 0x2c882cb1
#define EXP_POLY_QUADRATIC 0x76eb5fd4
#define EXP_POLY_CUBIC 0x78645b16
#define Q30_ONE 0x40000000
#define ALIAS_ZERO_BASE 0x8000              /* Aliasing 0 as published: -32768 */
#define ALIAS_OFFSET 0x4000
#define ALIAS_KNEE 0x6000
#define ONE_SIXTH_Q15 0x0555
#define OCTAVE_FIELD 0x1400                 /* five octaves of 1024 records */
#define LOOP_FLAG_BITS 31
#define FOUR_FRAMES 128                     /* 1/32 frame */
#define RECIPROCAL_SCALE 0x41000000
#define RECIPROCAL_SHIFT_BIAS 25
#define RATE_EXPONENT_BIAS 15
#define RATE_MANTISSA_CLEAR 0xf800
#define RATE_MANTISSA_ONE 0x0800
#define RATE_ENDED 0xc000                   /* the rate past Sample End */
#define BITS_FULL 0x7fff                    /* Bits 32.0 as published */
#define BITS_BIAS_A 0x4400
#define BITS_BIAS_B 0x4800
#define BITS_EXPONENT_BIAS 0x7c00
#define BITS_MANTISSA_CLEAR 0xfc00
#define BITS_MANTISSA_ONE 0x0400
#define LEVEL_EXPONENT_BIAS 7
#define LEVEL_MANTISSA_CLEAR 0xf000
#define ONE_THIRD_Q15 0x2aaa
#define HALF_Q15 0x4000
#define LINEAR_AM_ZERO_DB 0x4000            /* ENGINE_CHANNEL_MIX_ZERO_DB_CODE */
#define LEVEL_RISE 0xffe00000               /* the level a note starts from without Attack From Current */
#define SPLICE_DECAY 0x7e000000
#define LIMIT_KNEE 0x40000000
#define STEP_TWO 0x04000000                 /* two frames a frame, Q25 */
#define PITCH_SCALE_BITS 0x475a740e         /* 55924.05f: 2^26 / 1200, cents to Q26 octaves */

/* The derived bank and its kernel. */
#define BANK_PHASES 257
#define BANK_ROW_BYTES 64
#define BANK_RECORD_FIRST 1024
#define BANK_RECORD_STEP_SHIFT 5            /* 32 records an octave */
#define BANK_RECORD_HALF_STEP 16
#define BANK_PHASE_SHIFT 3                  /* 8 derived phases a stock phase */
#define BANK_FRACTION_SHIFT 28
#define KERNEL_FIRST_WORD_BYTES 192         /* tap 0 is word 48 of the stock span */
#define PCM_WORD_ADDRESS_BIAS 0x20000000
#define POSITION_PHASE_BITS 5
#define POSITION_PHASE_MASK 31
#define LOW_HALF_BIAS 0x8000
#define ROW_SUM_SHIFT 15
#define RESULT_ROUND_SHIFT 17
#define CACHE_LINE 64

/* Gather a route's CV for eight channels: route A bytes in \a, route B in
 * \b, as the stock stages do, from the CV table in d26-d31. */
.macro ROUTE da0, da1, db0, db1
    vtbl.8 \da0, {d26-d27}, \da0
    vtbl.8 \da1, {d26-d27}, \da1
    vtbx.8 \da0, {d28-d31}, \db0
    vtbx.8 \da1, {d28-d31}, \db1
.endm

/* A rate in q12 (eight s16) to its envelope coefficients in q11 and q12, as
 * audio_update_envelopes. Uses q7, q8. */
.macro RATE
    vqneg.s16 q12, q12
    vmov.i16 q11, #RATE_EXPONENT_BIAS
    vshr.s16 q8, q12, #11
    vqsub.s16 q8, q8, q11
    vmovl.s16 q7, d16
    vmovl.s16 q8, d17
    vmov.i16 q11, #RATE_MANTISSA_ONE
    vbic.i16 q12, #RATE_MANTISSA_CLEAR
    vqadd.s16 q12, q12, q11
    vqshl.s32 q12, q12, #3
    vshll.i16 q11, d24, #16
    vshll.i16 q12, d25, #16
    vqrshl.s32 q11, q11, q7
    vqrshl.s32 q12, q12, q8
    vmvn.i32 q7, #0x80000000
    vqsub.s16 q11, q7, q11
    vqsub.s16 q12, q7, q12
.endm

/* Eight words gathered by lane: the table in \t0-\t3, indices in d0-d3. */
.macro GATHER32 r0, r1, r2, r3, t0, t3
    vtbl.8 \r0, {\t0-\t3}, d0
    vtbl.8 \r1, {\t0-\t3}, d1
    vtbl.8 \r2, {\t0-\t3}, d2
    vtbl.8 \r3, {\t0-\t3}, d3
.endm

pool_save_cv:
    vst1.16 {d26-d29}, [r0]!
    vst1.16 {d30-d31}, [r0]
    bx lr

/* r0 = cents: (s32)((float)cents * 55924.05f), as the publisher's pitch base. */
pool_pitch_word:
    vmov s0, r0
    vcvt.f32.s32 s0, s0
    movw r1, #:lower16:PITCH_SCALE_BITS
    movt r1, #:upper16:PITCH_SCALE_BITS
    vmov s1, r1
    vmul.f32 s0, s0, s1
    vcvt.s32.f32 s0, s0
    vmov r0, s0
    bx lr

/* The eight channels' parts this frame: pitch CV and exponential FM, linear
 * FM (audio_resolve_exponential_fm_and_pitch_cv,
 * audio_apply_linear_fm_and_aliasing), and the envelope coefficients with
 * the gate up and down (audio_update_envelopes). */
pool_channels:
    push {r4, lr}
    vpush {d8-d15}
    mov r4, r0
    add r1, r4, #P_CV
    vld1.16 {d26-d29}, [r1]!
    vld1.16 {d30-d31}, [r1]
    movw r2, #:lower16:EXP_FM_ROUTE_A
    movt r2, #:upper16:EXP_FM_ROUTE_A
    vld1.16 {d22-d25}, [r2 :128]!
    ROUTE d22, d23, d24, d25
    vld1.16 {d24-d25}, [r2 :128]!
    vmull.s16 q0, d22, d24
    vmull.s16 q1, d23, d25
    vrshr.s32 q0, q0, #3
    vrshr.s32 q1, q1, #3
    vld1.16 {d22-d25}, [r2 :128]!
    ROUTE d22, d23, d24, d25
    vld1.16 {d24-d25}, [r2 :128]!
    vmlal.s16 q0, d22, d24
    vmlal.s16 q1, d23, d25
    vrshr.s32 q0, q0, #1
    vrshr.s32 q1, q1, #1
    vrshr.s16 q12, q12, #3
    vmlal.s16 q0, d22, d24
    vmlal.s16 q1, d23, d25
    add r1, r4, #P_CH_PITCH
    vst1.32 {d0-d3}, [r1]
    vld1.16 {d22-d25}, [r2 :128]!
    ROUTE d22, d23, d24, d25
    vld1.16 {d24-d25}, [r2 :128]!
    vqrdmulh.s16 q12, q11, q12
    vshll.s16 q0, d24, #11
    vshll.s16 q1, d25, #11
    add r1, r4, #P_CH_LINEAR_FM
    vst1.32 {d0-d3}, [r1]

    movw r2, #:lower16:ATTACK_ROUTE_A
    movt r2, #:upper16:ATTACK_ROUTE_A
    vld1.16 {d22-d23}, [r2]
    add r1, r2, #ATTACK_ROUTE_B_OFFSET
    vld1.16 {d24-d25}, [r1]
    ROUTE d22, d23, d24, d25
    add r1, r2, #ATTACK_DEPTH_OFFSET
    vld1.16 {d24-d25}, [r1]
    vqrdmulh.s16 q12, q11, q12
    vrshr.s16 q11, q12, #2
    vrshr.s16 q12, q12, #4
    vqadd.s16 q12, q12, q11
    add r1, r2, #ATTACK_BASE_OFFSET
    vld1.16 {d22-d23}, [r1]
    vqadd.s16 q12, q12, q11
    RATE
    add r1, r4, #P_ATTACK
    vst1.32 {d22-d25}, [r1]
    add r1, r2, #DECAY_ROUTE_A_OFFSET
    vld1.16 {d22-d23}, [r1]
    add r1, r2, #DECAY_ROUTE_B_OFFSET
    vld1.16 {d24-d25}, [r1]
    ROUTE d22, d23, d24, d25
    add r1, r2, #DECAY_DEPTH_OFFSET
    vld1.16 {d24-d25}, [r1]
    vqrdmulh.s16 q12, q11, q12
    vrshr.s16 q11, q12, #2
    vrshr.s16 q12, q12, #4
    vqadd.s16 q12, q12, q11
    add r1, r2, #DECAY_BASE_OFFSET
    vld1.16 {d22-d23}, [r1]
    vqadd.s16 q12, q12, q11
    RATE
    add r1, r4, #P_DECAY
    vst1.32 {d22-d25}, [r1]
    vpop {d8-d15}
    pop {r4, pc}

/* The coefficient past Sample End, which no setting moves (P_ENDED_RATE). */
pool_ended_rate:
    push {r4, lr}
    vpush {d8-d15}
    vmov.i16 q12, #RATE_ENDED
    RATE
    add r1, r0, #P_ENDED_RATE
    vst1.32 {d22-d23}, [r1]
    vpop {d8-d15}
    pop {r4, pc}

/* Each lane's gain from its level code, as audio_apply_exponential_am with
 * no CV, then Linear AM at 0 dB and no crossfade group, as those stages
 * leave a channel without them (P_GAIN). A lane's gain holds for its note. */
pool_gain:
    push {r4, lr}
    vpush {d8-d15}
    add r1, r0, #P_CODE
    vld1.16 {d24-d25}, [r1]
    vmov.i32 q11, #LEVEL_EXPONENT_BIAS
    vmovl.s16 q9, d24
    vmovl.s16 q10, d25
    vshr.s32 q9, q9, #12
    vshr.s32 q10, q10, #12
    vqsub.s32 q9, q9, q11
    vqsub.s32 q10, q10, q11
    vbic.i16 q12, #LEVEL_MANTISSA_CLEAR
    vqshl.s16 q12, q12, #3
    movw r2, #ONE_THIRD_Q15
    vmov.16 d2[0], r2
    vqrdmulh.s16 q11, q12, d2[0]
    vqrdmulh.s16 q12, q12, q11
    vshr.s16 q12, q12, #1
    vqadd.s16 q12, q12, q11
    vmov.i16 q11, #HALF_Q15
    vqadd.s16 q12, q12, q11
    vshll.i16 q11, d24, #16
    vshll.i16 q12, d25, #16
    vqrshl.s32 q9, q11, q9
    vqrshl.s32 q10, q12, q10
    vmov.i32 q11, #(LINEAR_AM_ZERO_DB << 16)
    vqrdmulh.s32 q9, q9, q11
    vqrdmulh.s32 q10, q10, q11
    vqshl.s32 q9, q9, #1
    vqshl.s32 q10, q10, #1
    vmvn.i32 q3, #0x80000000
    vqrdmulh.s32 q9, q9, q3
    vqrdmulh.s32 q10, q10, q3
    vqrdmulh.s32 q9, q9, q3
    vqrdmulh.s32 q10, q10, q3
    add r1, r0, #P_GAIN
    vst1.32 {d18-d21}, [r1]
    vpop {d8-d15}
    pop {r4, pc}

/* Four lanes (r1: group 0 or 1) from their channel's parts: step and cutoff
 * record, playhead, loop window and wrap, Sample End, and the position the
 * kernel reads. */
pool_lanes4:
    push {r4-r7, lr}
    vpush {d8-d15}
    mov r4, r0
    add r6, r4, r1, lsl #4                   @ the group's 32-bit lane fields
    add r7, r4, r1, lsl #5                   @ its playheads
    add r5, r4, r1, lsl #3                   @ its 16-bit fields

    /* Pitch: the channel's CV with the lane's word, through 2^x, plus the
     * channel's linear FM (audio_convert_pitch_to_phase_increment). */
    add r1, r6, #P_GATHER
    vld1.8 {d0-d1}, [r1]
    add r1, r4, #P_CH_PITCH
    vld1.32 {d8-d11}, [r1]
    vtbl.8 d20, {d8-d11}, d0
    vtbl.8 d21, {d8-d11}, d1
    add r1, r4, #P_CH_LINEAR_FM
    vld1.32 {d12-d15}, [r1]
    vtbl.8 d16, {d12-d15}, d0
    vtbl.8 d17, {d12-d15}, d1
    add r1, r6, #P_WORD
    vld1.32 {d0-d1}, [r1]
    vqadd.s32 q0, q10, q0
    vmov.i32 q11, #PITCH_BIAS_A
    vqadd.s32 q0, q0, q11
    vmov.i32 q11, #PITCH_BIAS_B
    vqadd.s32 q0, q0, q11
    vshr.s32 q11, q0, #26
    vbic.i32 q0, #PITCH_FRACTION_CLEAR
    vqshl.s32 q0, q0, #5
    movw r3, #:lower16:EXP_POLY_SCALE
    movt r3, #:upper16:EXP_POLY_SCALE
    vmov.32 d4[0], r3
    vqrdmulh.s32 q0, q0, d4[0]
    vqrdmulh.s32 q9, q0, q0
    vqrdmulh.s32 q2, q9, q0
    movw r3, #:lower16:EXP_POLY_QUADRATIC
    movt r3, #:upper16:EXP_POLY_QUADRATIC
    vmov.32 d6[0], r3
    vqrdmulh.s32 q9, q9, d6[0]
    movw r3, #:lower16:EXP_POLY_CUBIC
    movt r3, #:upper16:EXP_POLY_CUBIC
    vmov.32 d6[0], r3
    vqrdmulh.s32 q2, q2, d6[0]
    vqadd.s32 q0, q0, q9
    vmov.i32 q9, #Q30_ONE
    vqadd.s32 q0, q0, q2
    vqadd.s32 q0, q0, q9
    vqrshl.s32 q0, q0, q11
    vqadd.s32 q0, q0, q8
    add r1, r6, #P_STEP
    vst1.32 {d0-d1}, [r1]

    /* The cutoff record at Aliasing 0 with no CV. */
    vmov.i16 q11, #ALIAS_ZERO_BASE
    vqneg.s16 q11, q11
    vshr.s16 q11, q11, #1
    vmov.i16 q10, #ALIAS_OFFSET
    vqadd.s16 q11, q11, q10
    vmov.i16 q10, #ALIAS_KNEE
    vqsub.u16 q12, q11, q10
    vqshl.s16 q12, q12, #2
    vmin.u16 q11, q11, q10
    movw r1, #ONE_SIXTH_Q15
    vdup.16 q10, r1
    vqrdmulh.s16 q11, q11, q10
    vqabs.s32 q7, q0
    vqshl.s32 q7, q7, #1
    vclz.i32 q9, q7
    vshl.s32 q7, q7, q9
    vshrn.i32 d4, q7, #15
    vshr.u16 d4, d4, #6
    vmovn.i32 d14, q9
    vorr.i16 d4, #OCTAVE_FIELD
    vqshl.u16 d14, d14, #10
    vqsub.u16 d4, d4, d14
    vqrdmulh.s16 d4, d4, d24
    vqadd.s16 d4, d4, d22
    add r1, r5, #P_RECORD
    vst1.16 {d4}, [r1]

    /* audio_advance_channel_playheads: a rise loads Sample Start, then the
     * step << 7 is added, saturating, and a playhead stops at zero. */
    add r1, r7, #P_HEAD
    vld1.32 {d18-d21}, [r1]
    add r1, r6, #P_START
    vld1.32 {d4-d5}, [r1]
    add r1, r6, #P_RISE
    vld1.32 {d12-d13}, [r1]
    vshll.u32 q8, d4, #27
    vmovl.s32 q13, d12
    vbit q9, q8, q13
    vshll.u32 q8, d5, #27
    vmovl.s32 q13, d13
    vbit q10, q8, q13
    add r1, r6, #P_ENDED
    vld1.32 {d30-d31}, [r1]                  @ q15: past Sample End, kept to the end
    vbic q15, q15, q6
    add r1, r6, #P_LOOP
    vld1.32 {d24-d25}, [r1]                  @ q12: Loop Start and its mode bits
    add r1, r6, #P_LENGTH
    vld1.32 {d26-d27}, [r1]                  @ q13: Loop Length
    add r1, r6, #P_FRAMES
    vld1.32 {d28-d29}, [r1]                  @ q14: the frame count
    vmovl.s32 q5, d0
    vmovl.s32 q6, d1
    vqshl.s64 q5, q5, #7
    vqshl.s64 q6, q6, #7
    vqadd.s64 q9, q9, q5
    vqadd.s64 q10, q10, q6
    vshr.s64 q5, q9, #63
    vshr.s64 q6, q10, #63
    vbic q9, q9, q5
    vbic q10, q10, q6

    /* audio_apply_primary_loop_boundaries and _secondary_, with no CV:
     * q2 the loop start, q4 the loop end, then q2 the length. */
    vmov.i32 q8, #LOOP_FLAG_BITS
    vneg.f32 q6, q12
    vbic q2, q6, q8
    vneg.f32 q2, q2
    vshl.s32 q6, q6, #30
    vshr.s32 q6, q6, #31
    vmov.i32 q8, #FOUR_FRAMES
    vbsl q6, q13, q8
    vqsub.u32 q4, q14, q6
    vmin.u32 q2, q2, q4
    vmov q4, q12
    vbic.i32 q4, #LOOP_FLAG_BITS
    vqadd.s32 q6, q13, q4
    vshl.s32 q7, q12, #29
    vshr.s32 q7, q7, #31
    vbsl q7, q6, q2
    vmin.u32 q2, q2, q7
    vshl.s32 q6, q12, #31
    vshr.s32 q6, q6, #31
    vbsl q6, q4, q2
    vqadd.s32 q4, q6, q13
    vneg.f32 q4, q4
    vneg.f32 q4, q4
    vmov.i32 q6, #FOUR_FRAMES
    vqadd.u32 q7, q2, q6
    vmax.u32 q4, q4, q7
    vmin.u32 q4, q4, q14
    vqsub.u32 q2, q4, q2
    vmax.u32 q2, q2, q6

    /* audio_finalize_playheads_and_edges: wrap a looping playhead at or past
     * the loop end, mark the wraps, then the lanes past Sample End. */
    add r1, r6, #P_KEY
    vld1.32 {d12-d13}, [r1]
    add r1, r6, #P_UNGATED
    vld1.32 {d0-d1}, [r1]
    vorr q6, q6, q0
    add r1, r6, #P_LOOP_ON
    vld1.32 {d0-d1}, [r1]
    vand q6, q6, q0
    vand q2, q2, q6
    vqshl.u64 q9, q9, #5
    vqshl.u64 q10, q10, #5
    vuzp.32 q9, q10
    vcge.u32 q6, q10, q4
    vand q2, q2, q6
    vclz.i32 q6, q2
    vshl.u32 q7, q2, q6
    vrecpe.u32 q7, q7
    vmov.i32 q8, #RECIPROCAL_SHIFT_BIAS
    vqsub.s32 q6, q6, q8
    vshl.u32 q7, q7, q6
    vmov.i32 q6, #RECIPROCAL_SCALE
    vqrdmulh.s32 q7, q7, q6
    vqsub.u32 q6, q10, q4
    vqrdmulh.s32 q7, q7, q6
    vshr.u32 q7, q7, #6
    vmul.i32 q7, q7, q2
    vqsub.u32 q10, q10, q7
    vcge.u32 q6, q10, q4
    vand q2, q2, q6
    vmov.i32 q7, #0
    vcgt.u32 q6, q2, q7
    add r1, r6, #P_WRAPPED
    vst1.32 {d12-d13}, [r1]
    vqsub.u32 q10, q10, q2
    add r1, r6, #P_END
    vld1.32 {d14-d15}, [r1]
    vcge.u32 q7, q10, q7
    vorr q15, q15, q7
    add r1, r6, #P_ENDED
    vst1.32 {d30-d31}, [r1]
    vzip.32 q9, q10
    vshr.u64 q9, q9, #5
    vshr.u64 q10, q10, #5
    add r1, r7, #P_HEAD
    vst1.32 {d18-d21}, [r1]

    /* The position the kernel reads, as the phase modulation stage leaves it
     * with no Phase Mod: frame and phase, at most the frame count, from the
     * PCM's base; the residual below the phase. */
    vshl.s64 q9, q9, #5
    vshl.s64 q10, q10, #5
    vuzp.32 q9, q10
    vmin.u32 q10, q10, q14
    add r1, r6, #P_BASE
    vld1.32 {d14-d15}, [r1]
    vadd.i32 q10, q10, q7
    add r1, r6, #P_COORD
    vst1.32 {d20-d21}, [r1]
    add r1, r6, #P_RESID
    vst1.32 {d18-d19}, [r1]
    vpop {d8-d15}
    pop {r4-r7, pc}

/* The kernels, lane by lane: a sample before the channel stages into
 * P_SAMPLE, 0 for an idle lane. */
pool_interpolate:
    push {r4-r11, lr}
    vpush {d8-d15}
    mov r8, r0
    mov r9, #0
    vmov.i16 q15, #LOW_HALF_BIAS
1:  add r0, r8, r9, lsl #2
    ldr r1, [r0, #P_ACTIVE]
    cmp r1, #0
    moveq r0, #0
    beq 4f
    ldr r10, [r0, #P_STEP]
    ldr r7, [r0, #P_COORD]
    ldr r11, [r0, #P_RESID]
    add r1, r8, #P_RECORD
    add r1, r1, r9, lsl #1
    ldrh r5, [r1]
#ifndef POOL_STOCK_KERNEL
    cmp r10, #STEP_TWO
    ble 2f
#endif
    /* Steps above 2: the stock convolution and blend. */
    bl patch_convolve_channel
    vrshrn.i64 d0, q1, #RESULT_ROUND_SHIFT
    vmov r0, r1, d0
    sub r1, r1, r0                           @ r1 - r0, wrapping
    lsr r11, r11, #1
    smull r2, r3, r1, r11                    @ vqrdmulh.s32: (2ab + 2^31) >> 32
    adds r2, r2, #Q30_ONE
    adc r3, r3, #0
    lsl r3, r3, #1
    orr r3, r3, r2, lsr #31
    add r0, r0, r3
    b 3f
    /* Steps up to 2: one derived row of 32 taps. */
2:  sub r5, r5, #BANK_RECORD_FIRST
    and r2, r5, #((1 << BANK_RECORD_STEP_SHIFT) - 1)
    lsr r5, r5, #BANK_RECORD_STEP_SHIFT      @ record / 32, rounded half to even
    cmp r2, #BANK_RECORD_HALF_STEP
    addhi r5, r5, #1
    andeq r2, r5, #1
    addeq r5, r5, r2
    and r2, r7, #POSITION_PHASE_MASK         @ the derived phase: (phase << 32 | residual) * 256 / 2^37, rounded
    lsr r3, r11, #BANK_FRACTION_SHIFT
    add r3, r3, #1
    add r2, r3, r2, lsl #(BANK_PHASE_SHIFT + 1)
    lsr r2, r2, #1
    movw r3, #BANK_PHASES
    mla r2, r5, r3, r2
    movw r1, #:lower16:pool_bank
    movt r1, #:upper16:pool_bank
    add r1, r1, r2, lsl #6                   @ the row
    mov r6, #PCM_WORD_ADDRESS_BIAS
    add r6, r6, r7, lsr #POSITION_PHASE_BITS
    lsl r6, r6, #2
    add r6, r6, #KERNEL_FIRST_WORD_BYTES     @ the 32 PCM words
    bl kernel32
    vrshrn.i64 d0, q1, #RESULT_ROUND_SHIFT
    vqshl.s32 d0, d0, #2
    add r1, r8, r9, lsl #2
    add r1, r1, #P_SAMPLE
    vst1.32 {d0[0]}, [r1]                    @ stored from NEON: no wait for a core register
    b 6f
3:  qadd r0, r0, r0                          @ vqshl.s32 #2
    qadd r0, r0, r0
4:  add r1, r8, r9, lsl #2
    str r0, [r1, #P_SAMPLE]
6:  add r9, r9, #1
    cmp r9, #8
    blt 1b
    vpop {d8-d15}
    pop {r4-r11, pc}

/* r6 = 32 PCM words, r1 = a row of 32 taps, q15 = the low half's bias.
 * The 64-bit sum into d2, as convolution.S forms it: a word is
 * hi * 65536 + lo, and the low half is biased to a signed half. */
kernel32:
    pld [r6, #(3 * CACHE_LINE)]              @ the PCM a line past these 32 words, before the voice reaches it
    vld2.16 {d2-d5}, [r6]!
    vld1.16 {d6-d7}, [r1 :128]!
    veor q1, q1, q15
    vmull.s16 q5, d4, d6
    vmull.s16 q6, d2, d6
    vmov q13, q3
    vmlal.s16 q5, d5, d7
    vmlal.s16 q6, d3, d7
    mov r2, #3
5:  vld2.16 {d2-d5}, [r6]!
    vld1.16 {d6-d7}, [r1 :128]!
    veor q1, q1, q15
    vmlal.s16 q5, d4, d6
    vmlal.s16 q6, d2, d6
    vadd.i16 q13, q13, q3
    vmlal.s16 q5, d5, d7
    subs r2, r2, #1
    vmlal.s16 q6, d3, d7
    bgt 5b
    vpaddl.s16 q13, q13
    vpaddl.s32 q1, q5
    vpadal.s32 q1, q5
    vpadal.s32 q1, q13
    vshl.i64 q1, q1, #ROW_SUM_SHIFT
    vpadal.s32 q1, q6
    vadd.i64 d2, d2, d3
    bx lr

/* Four lanes (r1: group 0 or 1) from P_SAMPLE to P_OUT: Bits at full
 * resolution, the level, the envelope, splice smoothing, the soft limit,
 * the steal fade. */
pool_finish4:
    push {r4-r6, lr}
    vpush {d8-d15}
    mov r4, r0
    add r6, r4, r1, lsl #4
    add r5, r4, r1, lsl #3
    add r1, r6, #P_SAMPLE
    vld1.32 {d8-d9}, [r1]

    /* audio_apply_channel_bit_depth at Bits 32.0 with no CV. */
    movw r1, #BITS_FULL
    vdup.16 q12, r1
    vmov.i16 q11, #BITS_BIAS_A
    vqsub.s16 q12, q12, q11
    vqshl.s16 q12, q12, #1
    vrshr.s16 q12, q12, #1
    vmov.i16 q11, #BITS_BIAS_B
    vqadd.s16 q12, q12, q11
    vmov.i16 q11, #BITS_EXPONENT_BIAS
    vqsub.s16 q11, q12, q11
    vmovl.s16 q9, d22
    vshr.s32 q9, q9, #10
    vbic.i16 q12, #BITS_MANTISSA_CLEAR
    vmov.i16 q11, #BITS_MANTISSA_ONE
    vqadd.s16 q12, q12, q11
    vqshl.s16 q12, q12, #4
    vshll.i16 q11, d24, #16
    vqrdmulh.s32 q4, q4, q11
    vqshl.s32 q4, q4, q9
    vorr.i32 q4, #1
    vqneg.s32 q9, q9
    vqshl.s32 q4, q4, q9
    vshl.s32 q11, q11, #1
    vrecpe.u32 q11, q11
    vshr.u32 q11, q11, #1
    vqrdmulh.s32 q4, q4, q11
    vqshl.s32 q4, q4, #1

    /* audio_apply_channel_level_and_envelope with the lane's gate and rise:
     * coefficient q11; target q6; level q2; gain q14. */
    add r1, r6, #P_GAIN
    vld1.32 {d28-d29}, [r1]
    add r1, r6, #P_GATHER
    vld1.8 {d0-d1}, [r1]
    add r1, r4, #P_ATTACK
    vld1.32 {d16-d19}, [r1]
    vtbl.8 d12, {d16-d19}, d0
    vtbl.8 d13, {d16-d19}, d1
    add r1, r4, #P_DECAY
    vld1.32 {d16-d19}, [r1]
    vtbl.8 d22, {d16-d19}, d0
    vtbl.8 d23, {d16-d19}, d1
    add r1, r6, #P_HELD
    vld1.32 {d4-d5}, [r1]
    vbit q11, q6, q2
    add r1, r6, #P_ENDED
    vld1.32 {d16-d17}, [r1]
    add r1, r4, #P_ENDED_RATE
    vld1.32 {d0[], d1[]}, [r1]
    vbit q11, q0, q8
    vbic q6, q2, q8
    vmov.i32 q8, #0x80000000
    vand q6, q6, q8
    add r1, r6, #P_RISE
    vld1.32 {d0-d1}, [r1]
    add r1, r6, #P_KEEP
    vld1.32 {d16-d17}, [r1]
    vbic q0, q0, q8                          @ q0: a rise that starts the level again
    add r1, r6, #P_LEVEL
    vld1.32 {d4-d5}, [r1]
    movw r2, #:lower16:LEVEL_RISE
    movt r2, #:upper16:LEVEL_RISE
    vdup.32 q8, r2
    vbit q2, q8, q0
    vqadd.s32 q2, q2, q6
    vqrdmulh.s32 q2, q2, q11
    vqsub.s32 q2, q2, q6
    vst1.32 {d4-d5}, [r1]
    vqrdmulh.s32 q14, q14, q2
    vqrdmulh.s32 q4, q4, q14

    /* audio_smooth_splice_transitions on the lane's own state: q0 the rise
     * or wrap where the channel smooths; d24 its splice halfwords. */
    add r1, r6, #P_WRAPPED
    vld1.32 {d4-d5}, [r1]
    vorr q0, q0, q2
    movw r1, #:lower16:SPLICE_SMOOTH_BASE
    movt r1, #:upper16:SPLICE_SMOOTH_BASE
    vld1.16 {d16-d17}, [r1]
    add r1, r5, #P_GATHER16
    vld1.8 {d18}, [r1]
    vtbl.8 d24, {d16-d17}, d18
    vmovl.s16 q2, d24
    vand q0, q0, q2
    add r1, r6, #P_SPLICE_GUESS
    vld1.32 {d12-d13}, [r1]
    vqsub.s32 q6, q6, q4
    add r2, r6, #P_SPLICE_OFFSET
    vld1.32 {d16-d17}, [r2]
    add r3, r6, #P_SPLICE_LAST
    vld1.32 {d6-d7}, [r3]                    @ q3: the output before, loaded before the stores
    vqabs.s32 q10, q8
    vqrdmulh.s32 q10, q10, q8
    vqshl.s32 q10, q10, #3
    vqadd.s32 q6, q6, q10
    vqsub.s32 q6, q6, q10
    vbit q8, q6, q0
    vqadd.s32 q4, q4, q8
    vmov.i32 q6, #SPLICE_DECAY
    vqrdmulh.s32 q8, q8, q6
    vst1.32 {d16-d17}, [r2]
    vst1.32 {d8-d9}, [r3]
    vqsub.s32 q8, q4, q3
    vqadd.s32 q8, q4, q8
    vst1.32 {d16-d17}, [r1]

    /* audio_limit_channel_outputs: the soft limit, its knee shifted by the
     * channel's splice halfword. */
    vmovl.s16 q10, d24
    vqshl.s32 q6, q4, #31
    vqabs.s32 q4, q4
    vmov.i32 q12, #LIMIT_KNEE
    vshl.u32 q10, q12, q10
    vmin.u32 q10, q4, q10
    vqadd.u32 q8, q10, q12
    vqsub.u32 q8, q8, q4
    vqrdmulh.s32 q8, q8, q8
    vqshl.s32 q8, q8, #1
    vqsub.u32 q8, q12, q8
    vshr.u32 q8, q8, #1
    vqadd.u32 q8, q8, q10
    vqrdmulh.s32 q4, q8, q6
    vqshl.s32 q4, q4, #1

    /* A lane being taken fades; an idle lane is silent. */
    add r1, r6, #P_FADE
    vld1.32 {d0-d1}, [r1]
    vqrdmulh.s32 q2, q4, q0
    add r1, r6, #P_FADING
    vld1.32 {d0-d1}, [r1]
    vbit q4, q2, q0
    add r1, r6, #P_ACTIVE
    vld1.32 {d0-d1}, [r1]
    vand q4, q4, q0
    add r1, r6, #P_OUT
    vst1.32 {d8-d9}, [r1]
    vpop {d8-d15}
    pop {r4-r6, pc}

/* All eight lanes at once, for when both groups have a voice: the two
 * halves' work interleaves. As pool_lanes4. */
pool_lanes8:
    push {r4, lr}
    vpush {d8-d15}
    mov r4, r0
    add r1, r4, #P_GATHER
    vld1.8 {d0-d3}, [r1]
    add r1, r4, #P_CH_PITCH
    vld1.32 {d8-d11}, [r1]
    GATHER32 d20, d21, d22, d23, d8, d11
    add r1, r4, #P_CH_LINEAR_FM
    vld1.32 {d12-d15}, [r1]
    GATHER32 d16, d17, d18, d19, d12, d15
    vmov q6, q8
    vmov q7, q9
    add r1, r4, #P_WORD
    vld1.32 {d0-d3}, [r1]
    vqadd.s32 q0, q10, q0
    vqadd.s32 q1, q11, q1

    /* audio_convert_pitch_to_phase_increment */
    vmov.i32 q11, #PITCH_BIAS_A
    vqadd.s32 q0, q0, q11
    vqadd.s32 q1, q1, q11
    vmov.i32 q11, #PITCH_BIAS_B
    vqadd.s32 q0, q0, q11
    vqadd.s32 q1, q1, q11
    vshr.s32 q11, q0, #26
    vshr.s32 q12, q1, #26
    vbic.i32 q0, #PITCH_FRACTION_CLEAR
    vbic.i32 q1, #PITCH_FRACTION_CLEAR
    vqshl.s32 q0, q0, #5
    vqshl.s32 q1, q1, #5
    movw r3, #:lower16:EXP_POLY_SCALE
    movt r3, #:upper16:EXP_POLY_SCALE
    vmov.32 d4[0], r3
    vqrdmulh.s32 q0, q0, d4[0]
    vqrdmulh.s32 q1, q1, d4[0]
    vqrdmulh.s32 q9, q0, q0
    vqrdmulh.s32 q10, q1, q1
    vqrdmulh.s32 q2, q9, q0
    vqrdmulh.s32 q3, q10, q1
    movw r3, #:lower16:EXP_POLY_QUADRATIC
    movt r3, #:upper16:EXP_POLY_QUADRATIC
    vmov.32 d8[0], r3
    vqrdmulh.s32 q9, q9, d8[0]
    vqrdmulh.s32 q10, q10, d8[0]
    movw r3, #:lower16:EXP_POLY_CUBIC
    movt r3, #:upper16:EXP_POLY_CUBIC
    vmov.32 d8[0], r3
    vqrdmulh.s32 q2, q2, d8[0]
    vqrdmulh.s32 q3, q3, d8[0]
    vqadd.s32 q0, q0, q9
    vqadd.s32 q1, q1, q10
    vmov.i32 q9, #Q30_ONE
    vqadd.s32 q0, q0, q2
    vqadd.s32 q1, q1, q3
    vqadd.s32 q0, q0, q9
    vqadd.s32 q1, q1, q9
    vqrshl.s32 q0, q0, q11
    vqrshl.s32 q1, q1, q12
    vqadd.s32 q0, q0, q6
    vqadd.s32 q1, q1, q7
    add r1, r4, #P_STEP
    vst1.32 {d0-d3}, [r1]

    /* The cutoff record at Aliasing 0 with no CV. */
    vmov.i16 q11, #ALIAS_ZERO_BASE
    vqneg.s16 q11, q11
    vshr.s16 q11, q11, #1
    vmov.i16 q10, #ALIAS_OFFSET
    vqadd.s16 q11, q11, q10
    vmov.i16 q10, #ALIAS_KNEE
    vqsub.u16 q12, q11, q10
    vqshl.s16 q12, q12, #2
    vmin.u16 q11, q11, q10
    movw r1, #ONE_SIXTH_Q15
    vdup.16 q10, r1
    vqrdmulh.s16 q11, q11, q10
    vqabs.s32 q7, q0
    vqabs.s32 q8, q1
    vqshl.s32 q7, q7, #1
    vqshl.s32 q8, q8, #1
    vclz.i32 q9, q7
    vclz.i32 q10, q8
    vshl.s32 q7, q7, q9
    vshl.s32 q8, q8, q10
    vshrn.i32 d4, q7, #15
    vshrn.i32 d5, q8, #15
    vshr.u16 q2, q2, #6
    vmovn.i32 d14, q9
    vmovn.i32 d15, q10
    vorr.i16 q2, #OCTAVE_FIELD
    vqshl.u16 q7, q7, #10
    vqsub.u16 q2, q2, q7
    vqrdmulh.s16 q2, q2, q12
    vqadd.s16 q2, q2, q11
    add r1, r4, #P_RECORD
    vst1.16 {d4-d5}, [r1]

    /* audio_advance_channel_playheads: a rise loads Sample Start, then the
     * step << 7 is added, saturating, and a playhead stops at zero. */
    add r1, r4, #P_HEAD
    vld1.32 {d18-d21}, [r1]!
    vld1.32 {d22-d25}, [r1]
    add r1, r4, #P_START
    vld1.32 {d4-d7}, [r1]
    add r1, r4, #P_RISE
    vld1.32 {d12-d15}, [r1]
    vshll.u32 q8, d4, #27
    vmovl.s32 q13, d12
    vbit q9, q8, q13
    vshll.u32 q8, d5, #27
    vmovl.s32 q13, d13
    vbit q10, q8, q13
    vshll.u32 q8, d6, #27
    vmovl.s32 q13, d14
    vbit q11, q8, q13
    vshll.u32 q8, d7, #27
    vmovl.s32 q13, d15
    vbit q12, q8, q13
    add r1, r4, #P_ENDED
    vld1.32 {d4-d7}, [r1]
    vbic q2, q2, q6
    vbic q3, q3, q7
    vst1.32 {d4-d7}, [r1]
    vmovl.s32 q5, d0
    vmovl.s32 q6, d1
    vmovl.s32 q7, d2
    vmovl.s32 q8, d3
    vqshl.s64 q5, q5, #7
    vqshl.s64 q6, q6, #7
    vqshl.s64 q7, q7, #7
    vqshl.s64 q8, q8, #7
    vqadd.s64 q9, q9, q5
    vqadd.s64 q10, q10, q6
    vqadd.s64 q11, q11, q7
    vqadd.s64 q12, q12, q8
    vshr.s64 q5, q9, #63
    vshr.s64 q6, q10, #63
    vshr.s64 q7, q11, #63
    vshr.s64 q8, q12, #63
    vbic q9, q9, q5
    vbic q10, q10, q6
    vbic q11, q11, q7
    vbic q12, q12, q8

    /* audio_apply_primary_loop_boundaries and _secondary_, with no CV:
     * q2, q3 the loop start, q4, q5 the loop end, then q2, q3 the length. */
    add r1, r4, #P_LOOP
    add r2, r4, #P_LENGTH
    add r3, r4, #P_FRAMES
    vld1.32 {d12-d15}, [r1]
    vmov.i32 q8, #LOOP_FLAG_BITS
    vneg.f32 q6, q6
    vneg.f32 q7, q7
    vbic q2, q6, q8
    vbic q3, q7, q8
    vneg.f32 q2, q2
    vneg.f32 q3, q3
    vshl.s32 q6, q6, #30
    vshl.s32 q7, q7, #30
    vshr.s32 q6, q6, #31
    vshr.s32 q7, q7, #31
    vmov.i32 q8, #FOUR_FRAMES
    vld1.32 {d8-d11}, [r2]
    vbsl q6, q4, q8
    vbsl q7, q5, q8
    vld1.32 {d8-d11}, [r3]
    vqsub.u32 q4, q4, q6
    vqsub.u32 q5, q5, q7
    vmin.u32 q2, q2, q4
    vmin.u32 q3, q3, q5
    vld1.32 {d8-d11}, [r1]
    vbic.i32 q4, #LOOP_FLAG_BITS
    vbic.i32 q5, #LOOP_FLAG_BITS
    vld1.32 {d12-d15}, [r2]
    vqadd.s32 q6, q6, q4
    vqadd.s32 q7, q7, q5
    vld1.32 {d8-d11}, [r1]
    vshl.s32 q4, q4, #29
    vshl.s32 q5, q5, #29
    vshr.s32 q4, q4, #31
    vshr.s32 q5, q5, #31
    vbsl q4, q6, q2
    vbsl q5, q7, q3
    vmin.u32 q2, q2, q4
    vmin.u32 q3, q3, q5
    vld1.32 {d8-d11}, [r1]
    vshl.s32 q6, q4, #31
    vshl.s32 q7, q5, #31
    vshr.s32 q6, q6, #31
    vshr.s32 q7, q7, #31
    vbic.i32 q4, #LOOP_FLAG_BITS
    vbic.i32 q5, #LOOP_FLAG_BITS
    vbsl q6, q4, q2
    vbsl q7, q5, q3
    vld1.32 {d8-d11}, [r2]
    vqadd.s32 q4, q6, q4
    vqadd.s32 q5, q7, q5
    vneg.f32 q4, q4
    vneg.f32 q5, q5
    vneg.f32 q4, q4
    vneg.f32 q5, q5
    vmov.i32 q6, #FOUR_FRAMES
    vqadd.u32 q7, q2, q6
    vmax.u32 q4, q4, q7
    vqadd.u32 q7, q3, q6
    vmax.u32 q5, q5, q7
    vld1.32 {d14-d17}, [r3]
    vmin.u32 q4, q4, q7
    vmin.u32 q5, q5, q8
    vqsub.u32 q2, q4, q2
    vqsub.u32 q3, q5, q3
    vmax.u32 q2, q2, q6
    vmax.u32 q3, q3, q6

    /* audio_finalize_playheads_and_edges: wrap a looping playhead at or past
     * the loop end, mark the wraps, then mark the lanes past Sample End. */
    add r1, r4, #P_KEY
    vld1.32 {d12-d15}, [r1]
    add r1, r4, #P_UNGATED
    vld1.32 {d0-d3}, [r1]
    vorr q6, q6, q0
    vorr q7, q7, q1
    add r1, r4, #P_LOOP_ON
    vld1.32 {d0-d3}, [r1]
    vand q6, q6, q0
    vand q7, q7, q1
    vand q2, q2, q6
    vand q3, q3, q7
    vqshl.u64 q9, q9, #5
    vqshl.u64 q10, q10, #5
    vqshl.u64 q11, q11, #5
    vqshl.u64 q12, q12, #5
    vuzp.32 q9, q10
    vuzp.32 q11, q12
    vcge.u32 q6, q10, q4
    vcge.u32 q7, q12, q5
    vand q2, q2, q6
    vand q3, q3, q7
    vclz.i32 q6, q2
    vshl.u32 q7, q2, q6
    vrecpe.u32 q7, q7
    vmov.i32 q8, #RECIPROCAL_SHIFT_BIAS
    vqsub.s32 q6, q6, q8
    vshl.u32 q7, q7, q6
    vmov.i32 q6, #RECIPROCAL_SCALE
    vqrdmulh.s32 q7, q7, q6
    vqsub.u32 q6, q10, q4
    vqrdmulh.s32 q7, q7, q6
    vshr.u32 q7, q7, #6
    vmul.i32 q7, q7, q2
    vqsub.u32 q10, q10, q7
    vclz.i32 q6, q3
    vshl.u32 q7, q3, q6
    vrecpe.u32 q7, q7
    vmov.i32 q8, #RECIPROCAL_SHIFT_BIAS
    vqsub.s32 q6, q6, q8
    vshl.u32 q7, q7, q6
    vmov.i32 q6, #RECIPROCAL_SCALE
    vqrdmulh.s32 q7, q7, q6
    vqsub.u32 q6, q12, q5
    vqrdmulh.s32 q7, q7, q6
    vshr.u32 q7, q7, #6
    vmul.i32 q7, q7, q3
    vqsub.u32 q12, q12, q7
    vcge.u32 q6, q10, q4
    vcge.u32 q7, q12, q5
    vand q2, q2, q6
    vand q3, q3, q7
    vmov.i32 q7, #0
    vcgt.u32 q6, q2, q7
    vcgt.u32 q7, q3, q7
    add r1, r4, #P_WRAPPED
    vst1.32 {d12-d15}, [r1]
    vqsub.u32 q10, q10, q2
    vqsub.u32 q12, q12, q3
    add r1, r4, #P_END
    vld1.32 {d14-d17}, [r1]
    vcge.u32 q7, q10, q7
    vcge.u32 q8, q12, q8
    add r1, r4, #P_ENDED
    vld1.32 {d0-d3}, [r1]
    vorr q0, q0, q7
    vorr q1, q1, q8
    vst1.32 {d0-d3}, [r1]
    vzip.32 q9, q10
    vzip.32 q11, q12
    vshr.u64 q9, q9, #5
    vshr.u64 q10, q10, #5
    vshr.u64 q11, q11, #5
    vshr.u64 q12, q12, #5
    add r1, r4, #P_HEAD
    vst1.32 {d18-d21}, [r1]!
    vst1.32 {d22-d25}, [r1]

    /* The position the kernel reads, as the phase modulation stage leaves it
     * with no Phase Mod: frame and phase, at most the frame count, from the
     * PCM's base; the residual below the phase. */
    vshl.s64 q9, q9, #5
    vshl.s64 q10, q10, #5
    vshl.s64 q11, q11, #5
    vshl.s64 q12, q12, #5
    vuzp.32 q9, q10
    vuzp.32 q11, q12
    vld1.32 {d14-d17}, [r3]
    vmin.u32 q10, q10, q7
    vmin.u32 q12, q12, q8
    add r1, r4, #P_BASE
    vld1.32 {d14-d17}, [r1]
    vadd.i32 q10, q10, q7
    vadd.i32 q12, q12, q8
    add r1, r4, #P_COORD
    vst1.32 {d20-d21}, [r1]!
    vst1.32 {d24-d25}, [r1]
    add r1, r4, #P_RESID
    vst1.32 {d18-d19}, [r1]!
    vst1.32 {d22-d23}, [r1]

    vpop {d8-d15}
    pop {r4, pc}

/* All eight lanes at once, as pool_finish4. */
pool_finish8:
    push {r4, lr}
    vpush {d8-d15}
    mov r4, r0
    add r1, r4, #P_SAMPLE
    vld1.32 {d8-d11}, [r1]

    /* audio_apply_channel_bit_depth at Bits 32.0 with no CV. */
    movw r1, #BITS_FULL
    vdup.16 q12, r1
    vmov.i16 q11, #BITS_BIAS_A
    vqsub.s16 q12, q12, q11
    vqshl.s16 q12, q12, #1
    vrshr.s16 q12, q12, #1
    vmov.i16 q11, #BITS_BIAS_B
    vqadd.s16 q12, q12, q11
    vmov.i16 q11, #BITS_EXPONENT_BIAS
    vqsub.s16 q11, q12, q11
    vmovl.s16 q9, d22
    vmovl.s16 q10, d23
    vshr.s32 q9, q9, #10
    vshr.s32 q10, q10, #10
    vbic.i16 q12, #BITS_MANTISSA_CLEAR
    vmov.i16 q11, #BITS_MANTISSA_ONE
    vqadd.s16 q12, q12, q11
    vqshl.s16 q12, q12, #4
    vshll.i16 q11, d24, #16
    vshll.i16 q12, d25, #16
    vqrdmulh.s32 q4, q4, q11
    vqrdmulh.s32 q5, q5, q12
    vqshl.s32 q4, q4, q9
    vqshl.s32 q5, q5, q10
    vorr.i32 q4, #1
    vorr.i32 q5, #1
    vqneg.s32 q9, q9
    vqneg.s32 q10, q10
    vqshl.s32 q4, q4, q9
    vqshl.s32 q5, q5, q10
    vshl.s32 q11, q11, #1
    vshl.s32 q12, q12, #1
    vrecpe.u32 q11, q11
    vrecpe.u32 q12, q12
    vshr.u32 q11, q11, #1
    vshr.u32 q12, q12, #1
    vqrdmulh.s32 q4, q4, q11
    vqrdmulh.s32 q5, q5, q12
    vqshl.s32 q4, q4, #1
    vqshl.s32 q5, q5, #1

    add r1, r4, #P_GAIN
    vld1.32 {d28-d31}, [r1]                  @ the gain, in q14, q15

    /* audio_apply_channel_level_and_envelope, the lane's gate and rise:
     * coefficient q11, q12; target q6, q7; level q2, q3. */
    add r1, r4, #P_GATHER
    vld1.8 {d0-d3}, [r1]
    add r1, r4, #P_ATTACK
    vld1.32 {d16-d19}, [r1]
    GATHER32 d12, d13, d14, d15, d16, d19
    add r1, r4, #P_DECAY
    vld1.32 {d16-d19}, [r1]
    GATHER32 d22, d23, d24, d25, d16, d19
    add r1, r4, #P_HELD
    vld1.32 {d4-d7}, [r1]
    vbit q11, q6, q2
    vbit q12, q7, q3
    add r1, r4, #P_ENDED
    vld1.32 {d16-d19}, [r1]
    add r1, r4, #P_ENDED_RATE
    vld1.32 {d0[], d1[]}, [r1]
    vbit q11, q0, q8
    vbit q12, q0, q9
    vbic q6, q2, q8
    vbic q7, q3, q9
    vmov.i32 q8, #0x80000000
    vand q6, q6, q8
    vand q7, q7, q8
    add r1, r4, #P_RISE
    vld1.32 {d0-d3}, [r1]
    add r1, r4, #P_KEEP
    vld1.32 {d16-d19}, [r1]
    vbic q0, q0, q8                          @ q0, q1: a rise that starts the level again
    vbic q1, q1, q9
    add r1, r4, #P_LEVEL
    vld1.32 {d4-d7}, [r1]
    movw r2, #:lower16:LEVEL_RISE
    movt r2, #:upper16:LEVEL_RISE
    vdup.32 q8, r2
    vbit q2, q8, q0
    vbit q3, q8, q1
    vqadd.s32 q2, q2, q6
    vqadd.s32 q3, q3, q7
    vqrdmulh.s32 q2, q2, q11
    vqrdmulh.s32 q3, q3, q12
    vqsub.s32 q2, q2, q6
    vqsub.s32 q3, q3, q7
    vst1.32 {d4-d7}, [r1]
    vqrdmulh.s32 q14, q14, q2
    vqrdmulh.s32 q15, q15, q3
    vqrdmulh.s32 q4, q4, q14
    vqrdmulh.s32 q5, q5, q15

    /* audio_smooth_splice_transitions on the lane's own state: q0, q1 the
     * rise or wrap where the channel smooths; q12 its splice halfwords. */
    add r1, r4, #P_WRAPPED
    vld1.32 {d4-d7}, [r1]
    vorr q0, q0, q2
    vorr q1, q1, q3
    movw r1, #:lower16:SPLICE_SMOOTH_BASE
    movt r1, #:upper16:SPLICE_SMOOTH_BASE
    vld1.16 {d16-d17}, [r1]
    add r1, r4, #P_GATHER16
    vld1.8 {d18-d19}, [r1]
    vtbl.8 d24, {d16-d17}, d18
    vtbl.8 d25, {d16-d17}, d19
    vmovl.s16 q2, d24
    vmovl.s16 q3, d25
    vand q0, q0, q2
    vand q1, q1, q3
    add r3, r4, #P_SPLICE_LAST
    vld1.32 {d4-d7}, [r3]                    @ q2, q3: the output before, loaded before the stores
    add r1, r4, #P_SPLICE_GUESS
    vld1.32 {d12-d15}, [r1]
    vqsub.s32 q6, q6, q4
    vqsub.s32 q7, q7, q5
    add r2, r4, #P_SPLICE_OFFSET
    vld1.32 {d16-d19}, [r2]
    vqabs.s32 q10, q8
    vqabs.s32 q11, q9
    vqrdmulh.s32 q10, q10, q8
    vqrdmulh.s32 q11, q11, q9
    vqshl.s32 q10, q10, #3
    vqshl.s32 q11, q11, #3
    vqadd.s32 q6, q6, q10
    vqadd.s32 q7, q7, q11
    vqsub.s32 q6, q6, q10
    vqsub.s32 q7, q7, q11
    vbit q8, q6, q0
    vbit q9, q7, q1
    vqadd.s32 q4, q4, q8
    vqadd.s32 q5, q5, q9
    vmov.i32 q6, #SPLICE_DECAY
    vqrdmulh.s32 q8, q8, q6
    vqrdmulh.s32 q9, q9, q6
    vst1.32 {d16-d19}, [r2]
    vst1.32 {d8-d11}, [r3]
    vqsub.s32 q8, q4, q2
    vqsub.s32 q9, q5, q3
    vqadd.s32 q8, q4, q8
    vqadd.s32 q9, q5, q9
    vst1.32 {d16-d19}, [r1]

    /* audio_limit_channel_outputs: the soft limit, its knee shifted by the
     * channel's splice halfword. */
    vmovl.s16 q10, d24
    vmovl.s16 q11, d25
    vqshl.s32 q6, q4, #31
    vqshl.s32 q7, q5, #31
    vqabs.s32 q4, q4
    vqabs.s32 q5, q5
    vmov.i32 q12, #LIMIT_KNEE
    vshl.u32 q10, q12, q10
    vshl.u32 q11, q12, q11
    vmin.u32 q10, q4, q10
    vmin.u32 q11, q5, q11
    vqadd.u32 q8, q10, q12
    vqadd.u32 q9, q11, q12
    vqsub.u32 q8, q8, q4
    vqsub.u32 q9, q9, q5
    vqrdmulh.s32 q8, q8, q8
    vqrdmulh.s32 q9, q9, q9
    vqshl.s32 q8, q8, #1
    vqshl.s32 q9, q9, #1
    vqsub.u32 q8, q12, q8
    vqsub.u32 q9, q12, q9
    vshr.u32 q8, q8, #1
    vshr.u32 q9, q9, #1
    vqadd.u32 q8, q8, q10
    vqadd.u32 q9, q9, q11
    vqrdmulh.s32 q4, q8, q6
    vqrdmulh.s32 q5, q9, q7
    vqshl.s32 q4, q4, #1
    vqshl.s32 q5, q5, #1

    /* A lane being taken fades; an idle lane is silent. */
    add r1, r4, #P_FADE
    vld1.32 {d0-d3}, [r1]
    vqrdmulh.s32 q2, q4, q0
    vqrdmulh.s32 q3, q5, q1
    add r1, r4, #P_FADING
    vld1.32 {d0-d3}, [r1]
    vbit q4, q2, q0
    vbit q5, q3, q1
    add r1, r4, #P_ACTIVE
    vld1.32 {d0-d3}, [r1]
    vand q4, q4, q0
    vand q5, q5, q1
    add r1, r4, #P_OUT
    vst1.32 {d8-d11}, [r1]
    vpop {d8-d15}
    pop {r4, pc}

/* The zone EQ of four lanes (eq.S's GROUP, the stock channel EQ's
 * arithmetic): r0 the four samples, r1 the group's state (struct
 * eq_history_group), r2 its target (struct eq_group), r3 its glide steps,
 * [sp] the frames of glide left (512 on a new target). A group whose lanes
 * are flat or off passes its samples through. */
.macro POOL_GROUP input, lo, hi
    mov r6, r3
    vld1.32 {d4-d5}, [r3]!
    vorr d2, d4, d5
    vmov r1, r2, d2
    orr r2, r1, r2
    cmp r9, #0
    beq .Lmask_done\@
    vld1.32 {d0-d1}, [r7]!
    cmp r9, #1
    bne .Lmask_union\@
    vorr q2, q0, q0
    b .Lmask_store\@
.Lmask_union\@:
    vorr q2, q2, q0
.Lmask_store\@:
    vst1.32 {d4-d5}, [r6]
    b .Lmask_done2\@
.Lmask_done\@:
    add r7, r7, #16
.Lmask_done2\@:
    vorr d0, d4, d5
    vmov r4, r5, d0
    orrs r4, r4, r5
    bne .Lwet\@
    cmp r2, #0
    beq .Ldry\@
.Lwet\@:
    vpush {\lo-\hi}
    vshr.s32 \input, \input, #3
    mov r5, #5
.Lsection\@:
    vld1.32 {d20-d23}, [r3]!
    vld1.32 {d24-d27}, [r3]!
    vld1.32 {d28-d29}, [r3]!
    cmp r9, #0
    beq .Lsteady\@
    sub r4, r3, #80
    mov r0, #5
    /* q10..q14 hold the current coefficients. Update one vector at a
     * time through the data table so q4/q5 and histories remain untouched. */
    sub r1, r3, #80
.Lglide\@:
    vld1.32 {d0-d1}, [r4]
    cmp r9, #512
    bne .Lstep_ready\@
    vld1.32 {d2-d3}, [r7]
    vsub.i32 q1, q1, q0
    vshr.s32 q1, q1, #9
    vst1.32 {d2-d3}, [r8]
.Lstep_ready\@:
    cmp r9, #1
    vld1.32 {d2-d3}, [r8]!
    vadd.i32 q0, q0, q1
    bne .Lnot_final\@
    vld1.32 {d0-d1}, [r7]
.Lnot_final\@:
    add r7, r7, #16
    vst1.32 {d0-d1}, [r4]!
    subs r0, r0, #1
    bne .Lglide\@
    vld1.32 {d20-d23}, [r1]!
    vld1.32 {d24-d27}, [r1]!
    vld1.32 {d28-d29}, [r1]!
    b .Lcoeff_done\@
.Lsteady\@:
    add r7, r7, #80
    add r8, r8, #80
.Lcoeff_done\@:
    vld1.32 {d12-d15}, [r3]!
    vld1.32 {d16-d19}, [r3]!
    vld1.32 {d30-d31}, [r3]!
    vmovl.s32 q0, d30
    vmovl.s32 q1, d31
    vmlal.s32 q0, \lo, d20
    vmlal.s32 q1, \hi, d21
    vmlal.s32 q0, d12, d22
    vmlal.s32 q1, d13, d23
    vmlal.s32 q0, d14, d24
    vmlal.s32 q1, d15, d25
    vmlal.s32 q0, d16, d26
    vmlal.s32 q1, d17, d27
    vmlal.s32 q0, d18, d28
    vmlal.s32 q1, d19, d29
    vqrshrn.s64 d6, q0, #28
    vqrshrn.s64 d7, q1, #28
    /* Away from clipping, signed low 28 bits equal
     * acc - rounded(acc/2^28)*2^28. Save only that bounded fractional part
     * (also on clipping) so rounding noise has a zero at DC without windup. */
    vmovn.i64 d30, q0
    vmovn.i64 d31, q1
    vshl.i32 q15, q15, #4
    vshr.s32 q15, q15, #4
    sub r4, r3, #80
    vst1.32 {\lo-\hi}, [r4]!
    vst1.32 {d12-d13}, [r4]!
    vst1.32 {d6-d7}, [r4]!
    vst1.32 {d16-d17}, [r4]!
    vst1.32 {d30-d31}, [r4]!
    vorr \input, q3, q3
    subs r5, r5, #1
    bne .Lsection\@
    vqshl.s32 \input, \input, #3
    vpop {d0-d1}
    vld1.32 {d4-d5}, [r6]
    vbsl q2, \input, q0
    vorr \input, q2, q2
    b .Ldone\@
.Ldry\@:
    add r3, r3, #800
    add r7, r7, #400
    add r8, r8, #400
.Ldone\@:
.endm

pool_eq4:
    push {r4-r9, lr}
    vpush {d8-d15}
    ldr r9, [sp, #(7 * 4 + 64)]
    mov r12, r0
    mov r7, r2
    mov r8, r3
    mov r3, r1
    vld1.32 {d8-d9}, [r12]
    POOL_GROUP q4, d8, d9
    vst1.32 {d8-d9}, [r12]
    vpop {d8-d15}
    pop {r4-r9, pc}
