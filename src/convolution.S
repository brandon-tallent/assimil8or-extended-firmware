/* The eight channels' sinc convolution, bit for bit the stock result in
 * fewer cycles.
 *
 * The stock stage multiplies each channel's 128 PCM words by two adjacent
 * rows of its cutoff record, 32 bits by 16, into 64-bit sums that cannot
 * saturate, and rounds each sum once. It starts each sum again at the fifth
 * tap, so a row's first four taps (3 at most in the bank) count for nothing.
 * This stage forms the same two sums of taps 4 to 127 from 16-bit
 * multiplies. A PCM word is hi * 65536 + lo. The low half is
 * biased to a signed half (lo - 32768), and the bias returns as 32768 times
 * the row's sum:
 *
 *     sum(word * tap) = 65536 * sum(hi * tap) + sum((lo - 32768) * tap)
 *                       + 32768 * sum(tap)
 *
 * No lane can wrap. Over the bank the stock builds, the largest sum of tap
 * magnitudes that share a 32-bit lane is 39,937 of 65,536, and every sum of
 * the taps that share a 16-bit lane lies within a signed half.
 *
 * patch_convolve_0_to_3 replaces the stage's first instruction and
 * patch_convolve_4_to_7 the first instruction of its second half. Each
 * returns to the stock blend of its four channels, which follows it in the
 * stock image. Entry state, as the stock stage has it: r7 and r8 hold the
 * first two channels' position words (frame << 5 | phase), r2 addresses the
 * other six, r9-r12 hold the eight cutoff records as halves, q9 and q11 the
 * fractions the blends use. Exit state: the two row results of each channel
 * in d20, d21, d24 and d25, r2 past the position words. r0, r1 and lr are
 * kept; r3-r12 are dead after the stage, as in the stock.
 *
 * NEON: the stock stage leaves q0 and q13-q15 alone, and later stages read
 * them. This one uses q13-q15 and keeps them in patch_convolve_saved.
 */
.syntax unified
.cpu cortex-a8
.fpu neon
.arm
.text
.equ PCM_WORD_ADDRESS_BIAS, 0x20000000        @ a position's frame plus this, times four, is its word's address
.equ POSITION_PHASE_BITS, 5
.equ POSITION_PHASE_MASK, 31
.equ ROW_SHIFT, 8                             @ a row is 128 halfword taps
.equ ROW_BYTES, 256
.equ ROWS_PER_RECORD_LESS_ONE_SHIFT, 5        @ 33 rows a record: record + (record << 5)
.equ CUTOFF_HALF_BITS, 16
.equ TAP_PASSES_AFTER_FIRST, 15               @ eight taps a pass
.equ LOW_HALF_BIAS, 0x8000
.equ ROW_SUM_SHIFT, 15                        @ the bias's weight against the low half
.equ RESULT_ROUND_SHIFT, 17                   @ the stock rounds twice the sum by 18
.equ PCM_CACHE_LINE_BYTES, 64
.equ PCM_LAST_WORD_LINE, 508                  @ the last line of 128 words from a word-aligned address
.equ SAVED_FIRST_BYTES, 32                    @ d26-d29, then d30-d31

.global patch_convolve_0_to_3, patch_convolve_4_to_7, patch_convolve_channel

/* One channel: the cutoff record in r5, the position word in r7; the two
 * rounded row results into \result. */
.macro CHANNEL result
    bl patch_convolve_channel
    vrshrn.i64 \result, q1, #RESULT_ROUND_SHIFT
.endm

patch_convolve_0_to_3:
    mov r3, lr
    movw r4, #:lower16:patch_convolve_saved
    movt r4, #:upper16:patch_convolve_saved
    vst1.32 {d26-d29}, [r4 :128]!
    vst1.32 {d30-d31}, [r4 :128]
    vmov.i16 q15, #LOW_HALF_BIAS
    uxth r5, r9
    CHANNEL d20
    mov r7, r8
    lsr r5, r9, #CUTOFF_HALF_BITS
    CHANNEL d21
    ldm r2!, {r7, r9}
    uxth r5, r10
    CHANNEL d24
    mov r7, r9
    lsr r5, r10, #CUTOFF_HALF_BITS
    CHANNEL d25
    b audio_blend_channels_0_to_3

patch_convolve_4_to_7:
    ldm r2!, {r7, r9}
    uxth r5, r11
    CHANNEL d20
    mov r7, r9
    lsr r5, r11, #CUTOFF_HALF_BITS
    CHANNEL d21
    ldm r2!, {r7, r9}
    uxth r5, r12
    CHANNEL d24
    mov r7, r9
    lsr r5, r12, #CUTOFF_HALF_BITS
    CHANNEL d25
    movw r4, #:lower16:patch_convolve_saved
    movt r4, #:upper16:patch_convolve_saved
    vld1.32 {d26-d29}, [r4 :128]!
    vld1.32 {d30-d31}, [r4 :128]
    mov lr, r3
    b audio_blend_channels_4_to_7

/* r5 = cutoff record, r7 = position word, q15 = the low half's bias.
 * Leaves the two rows' sums in q1 as 64-bit lanes. Uses r4-r7, q1-q8, q13
 * and q14; r8 and r9 hold the callers' next positions. The voice pool
 * (ext/voice_render.S) calls it for steps above 2. */
patch_convolve_channel:
    mov r6, #PCM_WORD_ADDRESS_BIAS
    add r6, r6, r7, lsr #POSITION_PHASE_BITS
    lsl r6, r6, #2                            @ r6 = the 128 PCM words
    and r7, r7, #POSITION_PHASE_MASK
    add r7, r7, r5
    add r7, r7, r5, lsl #ROWS_PER_RECORD_LESS_ONE_SHIFT
    movw r4, #:lower16:AUDIO_RENDER_Q15_TABLE_BANK_BASE
    movt r4, #:upper16:AUDIO_RENDER_Q15_TABLE_BANK_BASE
    add r7, r4, r7, lsl #ROW_SHIFT            @ r7 = the phase's row
    add r5, r7, #ROW_BYTES                    @ r5 = the next phase's row
    pld [r6, #(0 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #(1 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #(2 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #(3 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #(4 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #(5 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #(6 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #(7 * PCM_CACHE_LINE_BYTES)]
    pld [r6, #PCM_LAST_WORD_LINE]
    mov r4, #TAP_PASSES_AFTER_FIRST

    /* Taps 4 to 7 start the sums; taps 0 to 3 are left out, as in the stock.
     * q1 low halves, q2 high halves; q3 and q4 the two rows; q5-q8 high and
     * low halves times each row; q13 and q14 the rows' sums in 16-bit lanes. */
    vld2.16 {d2-d5}, [r6]!
    vld1.16 {d6-d7}, [r7 :128]!
    vld1.16 {d8-d9}, [r5 :128]!
    veor q1, q1, q15
    vmull.s16 q5, d5, d7
    vmull.s16 q7, d5, d9
    vmull.s16 q6, d3, d7
    vmull.s16 q8, d3, d9
    vmov.i32 d26, #0
    vorr d27, d7, d7
    vmov.i32 d28, #0
    vorr d29, d9, d9
1:  vld2.16 {d2-d5}, [r6]!
    vld1.16 {d6-d7}, [r7 :128]!
    vld1.16 {d8-d9}, [r5 :128]!
    veor q1, q1, q15
    vmlal.s16 q5, d4, d6
    vmlal.s16 q7, d4, d8
    vmlal.s16 q6, d2, d6
    vmlal.s16 q8, d2, d8
    vadd.i16 q13, q13, q3
    vmlal.s16 q5, d5, d7
    vmlal.s16 q7, d5, d9
    vadd.i16 q14, q14, q4
    vmlal.s16 q6, d3, d7
    subs r4, r4, #1
    vmlal.s16 q8, d3, d9
    bgt 1b

    /* Each row: ((2 * high sum + row sum) << 15) + low sum, as 64 bits. */
    vpaddl.s16 q13, q13
    vpaddl.s16 q14, q14
    vpaddl.s32 q1, q5
    vpadal.s32 q1, q5
    vpadal.s32 q1, q13
    vshl.i64 q1, q1, #ROW_SUM_SHIFT
    vpadal.s32 q1, q6
    vpaddl.s32 q2, q7
    vpadal.s32 q2, q7
    vpadal.s32 q2, q14
    vshl.i64 q2, q2, #ROW_SUM_SHIFT
    vpadal.s32 q2, q8
    vadd.i64 d2, d2, d3
    vadd.i64 d3, d4, d5
    bx lr
