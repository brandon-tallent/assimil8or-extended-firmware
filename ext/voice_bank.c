#include "ext.h"
#include "voices.h"

/* The pool's short kernel for steps up to 2: research/a8-short-kernel's
 * win32-p256-c32-1row, built from the stock bank once when the extension
 * loads. A row is taps 48 to 79 of the stock rows, blended between the two
 * nearest stock phases (257 phases), times a Kaiser window (beta 4) centred
 * on the row's own position, scaled back to the stock row's sum of taps 4 to
 * 127 and rounded half to even. Records 1024 to 2048 in steps of 32 cover
 * steps up to 2. The host model's rows are these, tap for tap. */

s16 pool_bank[POOL_BANK_RECORDS][POOL_BANK_PHASES][POOL_BANK_TAPS] __attribute__((section(".pool_bank"), aligned(64)));

#define STOCK_BANK          0x9c000000u /* AUDIO_RENDER_Q15_TABLE_BANK_BASE */
#define STOCK_PHASES        33u
#define STOCK_TAPS          128u
#define STOCK_FIRST_TAP     4u          /* the stock sums start at tap 4 */
#define RECORD_FIRST        1024u
#define RECORD_STEP         32u
#define FIRST_TAP           48u         /* the window's taps in the stock row */
#define CENTRE_TAP          63u
#define PHASE_STEPS         8u          /* derived phases a stock phase */
#define POSITION_STEPS      256u        /* a frame's derived positions */
#define WINDOW_POSITIONS    (16u * POSITION_STEPS + 1u) /* |t| from 0 to 16 frames */
#define KAISER_BETA         4.0
#define HALF_WIDTH          16.0
#define TAP_MIN             (-32768)
#define TAP_MAX             32767

static double square_root(double x) { double r; __asm__("vsqrt.f64 %P0, %P1" : "=w"(r) : "w"(x)); return r; }
static s32 round_even(double x) { float r; s32 v; __asm__("vcvtr.s32.f64 %0, %P1" : "=t"(r) : "w"(x)); __asm__("vmov %0, %1" : "=r"(v) : "t"(r)); return v; }

/* I0 by its power series, to where a term no longer changes the sum. */
static double bessel_i0(double x)
{
    double h = x / 2.0, term = 1.0, sum = 1.0;
    for (u32 k = 1;; ++k) {
        term = term * (h / k) * (h / k);
        double next = sum + term;
        if (next == sum) return sum;
        sum = next;
    }
}

static const s16 *stock_row(u32 record, u32 phase)
{
    return (const s16 *)(STOCK_BANK + (record * STOCK_PHASES + phase) * STOCK_TAPS * sizeof(s16));
}

u32 pool_bank_build(void)
{
    u32 started = cpu_cycles();
    double *window = malloc(WINDOW_POSITIONS * sizeof(double));
    if (!window) return 0;
    double scale0 = bessel_i0(KAISER_BETA);
    for (u32 m = 0; m < WINDOW_POSITIONS; ++m) {
        double t = (double)m / POSITION_STEPS / HALF_WIDTH, u = 1.0 - t * t;
        window[m] = bessel_i0(KAISER_BETA * square_root(u > 0.0 ? u : 0.0)) / scale0;
    }
    for (u32 k = 0; k < POOL_BANK_RECORDS; ++k) {
        u32 record = RECORD_FIRST + k * RECORD_STEP;
        s32 sums[STOCK_PHASES];
        for (u32 phase = 0; phase < STOCK_PHASES; ++phase) {
            const s16 *row = stock_row(record, phase);
            s32 sum = 0;
            for (u32 j = STOCK_FIRST_TAP; j < STOCK_TAPS; ++j) sum += row[j];
            sums[phase] = sum;
        }
        for (u32 p = 0; p < POOL_BANK_PHASES; ++p) {
            u32 lo = p / PHASE_STEPS < STOCK_PHASES - 2u ? p / PHASE_STEPS : STOCK_PHASES - 2u;
            double f = (double)p / PHASE_STEPS - lo;
            const s16 *a = stock_row(record, lo), *b = stock_row(record, lo + 1u);
            double taps[POOL_BANK_TAPS], sum = 0.0;
            for (u32 j = 0; j < POOL_BANK_TAPS; ++j) {
                u32 tap = FIRST_TAP + j;
                s32 at = (s32)(tap * POSITION_STEPS) - (s32)(CENTRE_TAP * POSITION_STEPS + p);
                taps[j] = (a[tap] * (1.0 - f) + b[tap] * f) * window[at < 0 ? -at : at];
                sum += taps[j];
            }
            /* The stock row nearest the position, rounded half to even. */
            u32 nearest = p / PHASE_STEPS, rest = p % PHASE_STEPS;
            if (rest > PHASE_STEPS / 2u || (rest == PHASE_STEPS / 2u && (nearest & 1u))) ++nearest;
            double want = sums[nearest < STOCK_PHASES ? nearest : STOCK_PHASES - 1u];
            double scale = sum > 1.0 || sum < -1.0 ? want / sum : 1.0;
            for (u32 j = 0; j < POOL_BANK_TAPS; ++j) {
                s32 v = round_even(taps[j] * scale);
                pool_bank[k][p][j] = (s16)(v < TAP_MIN ? TAP_MIN : v > TAP_MAX ? TAP_MAX : v);
            }
        }
    }
    free(window);
    return cpu_cycles() - started;
}
