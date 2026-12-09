/* The voice pool's lanes as voice_render.S reads them: eight lanes side by
 * side, in the stock renderer's units. voices.c fills them. */
#ifndef VOICES_H
#define VOICES_H

#define POOL_LANES 8u

/* Masks are all ones or zero. A lane's channel is the engine channel whose
 * CV routes, envelope rates and splice setting it uses. */
struct pool_lanes {
    s32 word[POOL_LANES];        /* pitch word, Q26 octaves (resolved row +00h) */
    u32 start[POOL_LANES];       /* Sample Start, 1/32 frame (+20h) */
    u32 loop[POOL_LANES];        /* Loop Start and the loop-length mode bits (+40h) */
    u32 length[POOL_LANES];      /* Loop Length (+60h) */
    u32 end[POOL_LANES];         /* Sample End and the zone (+80h) */
    u32 frames[POOL_LANES];      /* the sample's frames (+A0h) */
    u32 base[POOL_LANES];        /* PCM position of frame 0 (+C0h) */
    u64 head[POOL_LANES];        /* playhead, frame in the high word */
    s32 level[POOL_LANES];       /* envelope, Q31 */
    u32 rise[POOL_LANES];        /* the note starts this frame */
    u32 held[POOL_LANES];        /* the envelope's gate: key or sustain down, or One Shot */
    u32 key[POOL_LANES];         /* the gate a Gated loop follows */
    u32 loop_on[POOL_LANES];
    u32 ungated[POOL_LANES];     /* Loop Mode is not Gated */
    u32 keep[POOL_LANES];        /* Attack From Current */
    u32 ended[POOL_LANES];       /* past Sample End */
    u32 active[POOL_LANES];
    s16 code[POOL_LANES];        /* level code (+E0h) */
    u8 gather[4 * POOL_LANES];   /* byte indices of each lane's channel word in an eight-word table */
    u8 gather16[2 * POOL_LANES]; /* the same for an eight-halfword table */
    s32 step[POOL_LANES];
    u32 coord[POOL_LANES];       /* frame << 5 | phase, counted in words from 80000000h */
    u32 resid[POOL_LANES];       /* the position's fraction below the phase */
    u16 record[POOL_LANES];      /* cutoff record */
    u32 wrapped[POOL_LANES];
    s32 sample[POOL_LANES];      /* interpolated, before the channel stages */
    s32 out[POOL_LANES];
    s32 splice_guess[POOL_LANES];/* the splice smoother's state, as the stock's per channel */
    s32 splice_offset[POOL_LANES];
    s32 splice_last[POOL_LANES];
    s32 fade[POOL_LANES];        /* gain while a lane is taken, Q31 */
    u32 fading[POOL_LANES];
    s32 attack[POOL_LANES];      /* per channel this frame: the envelope coefficient with the gate up */
    s32 decay[POOL_LANES];       /* and down */
    s32 ended_rate[4];           /* the coefficient past Sample End */
    s16 cv[24];                  /* the CV inputs this frame */
    s32 gain[POOL_LANES];        /* level code to gain, from the note's start */
    s32 ch_pitch[POOL_LANES];    /* per channel this frame: pitch CV and exponential FM, Q26 */
    s32 ch_linear_fm[POOL_LANES];/* and linear FM, a step */
} __attribute__((aligned(64)));

#define POOL_OFFSETS(X) X(word, 0) X(start, 32) X(loop, 64) X(length, 96) X(end, 128) X(frames, 160) \
    X(base, 192) X(head, 224) X(level, 288) X(rise, 320) X(held, 352) X(key, 384) X(loop_on, 416) \
    X(ungated, 448) X(keep, 480) X(ended, 512) X(active, 544) X(code, 576) X(gather, 592) \
    X(gather16, 624) X(step, 640) X(coord, 672) X(resid, 704) X(record, 736) X(wrapped, 752) \
    X(sample, 784) X(out, 816) X(splice_guess, 848) X(splice_offset, 880) X(splice_last, 912) \
    X(fade, 944) X(fading, 976) X(attack, 1008) X(decay, 1040) X(ended_rate, 1072) X(cv, 1088) \
    X(gain, 1136) X(ch_pitch, 1168) X(ch_linear_fm, 1200)

/* voice_render.S. A group is lanes 0-3 or 4-7. */
void pool_channels(struct pool_lanes *p);       /* the channels' pitch CV, FM and envelope rates */
void pool_ended_rate(struct pool_lanes *p);     /* the envelope coefficient past Sample End, once */
void pool_gain(struct pool_lanes *p);           /* each lane's gain from its level code */
void pool_lanes4(struct pool_lanes *p, u32 group); /* steps, records, playheads, positions */
void pool_lanes8(struct pool_lanes *p);         /* the same for all eight lanes */
void pool_interpolate(struct pool_lanes *p);    /* the kernels */
void pool_finish4(struct pool_lanes *p, u32 group); /* Bits, level, envelope, splice, limit */
void pool_finish8(struct pool_lanes *p);        /* the same for all eight lanes */
/* Four lanes' zone EQ, as eq.S's GROUP: the samples, the group's state,
 * target bank and glide steps, and the glide's frames left. */
void pool_eq4(s32 *samples, struct eq_history_group *state, const struct eq_group *target,
              s32 (*steps)[5][4], u32 glide);
s32 pool_pitch_word(s32 cents);                 /* the publisher's cents to Q26 octaves */
void pool_save_cv(s16 *cv);                     /* the renderer's CV registers */

/* The derived bank (voice_bank.c): 33 records of 257 one-row phases of 32
 * taps for steps up to 2, cutoff records 1024 to 2048 in steps of 32. */
#define POOL_BANK_RECORDS 33u
#define POOL_BANK_PHASES 257u
#define POOL_BANK_TAPS 32u
extern s16 pool_bank[POOL_BANK_RECORDS][POOL_BANK_PHASES][POOL_BANK_TAPS];
u32 pool_bank_build(void);                      /* cycles it took */

#endif
