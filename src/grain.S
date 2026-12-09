/* Grain mode's two places in the stock renderer; ext/grains.c renders the
 * grains. A third serves resampling.
 *
 * patch_grain_capture_steps replaces the first instruction of the stock
 * playhead stage. q4/q5 hold the eight channels' pitch steps for this frame,
 * after pitch CV, FM and Aliasing; r5 is dead until the stage's last
 * instruction sets it. While patch_direction_hook is set it runs here,
 * before the playheads load, with the frame's gate bytes (d1) in
 * patch_frame_gates.
 *
 * patch_grain_mix_stage replaces the first instruction of the stock bit-depth
 * stage, which follows the convolution. q4/q5 hold the eight rendered samples
 * before channel effects; r4 and the flags are dead. The hook is C built for
 * general registers only, so NEON state needs no saving.
 *
 * patch_resample_frame replaces the first two instructions of the stock
 * 48 kHz capture stage, which form the Sample input's stereo frame in d0.
 * While a source is set, d0 is that channel's last output and the next
 * channel's. Before that, the Sample input's frame is kept in
 * patch_input_frame for the mix effects. r5 and the flags are dead until the stage's next instruction.
 */
.syntax unified
.cpu cortex-a8
.fpu neon
.arm
.text
.global patch_grain_capture_steps, patch_grain_mix_stage, patch_resample_frame

patch_grain_capture_steps:
    movw	r5, #:lower16:patch_grain_steps
    movt	r5, #:upper16:patch_grain_steps
    vst1.32	{d8-d11}, [r5]
    movw	r5, #:lower16:patch_direction_hook
    movt	r5, #:upper16:patch_direction_hook
    ldr	r5, [r5]
    cmp	r5, #0
    bne	1f
    vld1.32	{d18-d21}, [r2 :128]!
    b	audio_advance_channel_playheads + 4
1:  push	{r0-r3, r12, lr}
    ldr	r0, =patch_frame_gates
    vst1.32	{d1}, [r0]
    mov	r12, r5
    mov	r5, sp
    bic	sp, sp, #7
    blx	r12
    mov	sp, r5
    pop	{r0-r3, r12, lr}
    vld1.32	{d18-d21}, [r2 :128]!
    b	audio_advance_channel_playheads + 4

/* patch_loop_capture replaces the first instruction of the stock playhead
 * wrap. q2/q3 hold the eight channels' live loop lengths and q4/q5 their
 * live loop ends, in 1/32 frames; r5 is dead until the stage sets it. */
.global patch_loop_capture
patch_loop_capture:
    movw	r5, #:lower16:patch_loop_window
    movt	r5, #:upper16:patch_loop_window
    vst1.32	{d4-d7}, [r5]!
    vst1.32	{d8-d11}, [r5]
    vmovl.u8	q6, d1
    b	audio_finalize_playheads_and_edges + 4

patch_resample_frame:
    vrhadd.s32	d0, d10, d12
    vqshl.s32	d0, d0, #4
    movw	r5, #:lower16:patch_input_frame
    movt	r5, #:upper16:patch_input_frame
    vst1.32	{d0}, [r5]
    movw	r5, #:lower16:patch_resample_source
    movt	r5, #:upper16:patch_resample_source
    ldr	r5, [r5]
    cmp	r5, #0
    beq	audio_capture_48khz_frame + 8
    vld1.32	{d0}, [r5]
    b	audio_capture_48khz_frame + 8

patch_grain_mix_stage:
    movw	r4, #:lower16:patch_grain_hook
    movt	r4, #:upper16:patch_grain_hook
    ldr	r4, [r4]
    cmp	r4, #0
    beq	1f
    push	{r0-r3, r12, lr}
    ldr	r0, =patch_grain_mix
    ldr	r1, =patch_grain_steps
    vst1.32	{d8-d11}, [r0]
    mov	r12, r4
    mov	r4, sp
    bic	sp, sp, #7
    blx	r12
    mov	sp, r4
    ldr	r0, =patch_grain_mix
    vld1.32	{d8-d11}, [r0]
    pop	{r0-r3, r12, lr}
1:  vld1.16	{d22-d25}, [r2 :128]!
    b	audio_apply_channel_bit_depth + 4
.ltorg

/* patch_mix_bus replaces the first instruction of the stock stereo output
 * filter. d0 holds the two mix samples as the outputs take them and d1 the
 * two output trims. The hook is general-register C; r4 is dead here. */
.global patch_mix_bus
patch_mix_bus:
    push	{r0-r4, r12, lr}
    ldr	r4, =patch_mix_fx_hook
    ldr	r12, [r4]
    cmp	r12, #0
    beq	1f
    ldr	r0, =patch_mix_frame
    vst1.32	{d0-d1}, [r0]
    mov	r4, sp
    bic	sp, sp, #7
    blx	r12
    mov	sp, r4
    ldr	r0, =patch_mix_frame
    vld1.32	{d0}, [r0]
1:  pop	{r0-r4, r12, lr}
    vld1.32	{d1-d3}, [r2 :64]!
    b	audio_filter_stereo_mix_output + 4
.ltorg

/* patch_pan_capture replaces the first instruction of the stock pan stage.
 * q4/q5 hold the eight channels after their Mix Output Level, mute and
 * solo: the mix effects' post-fader sends read them. r0 is saved here. */
.global patch_pan_capture
patch_pan_capture:
    push	{r0}
    movw	r0, #:lower16:patch_fader_out
    movt	r0, #:upper16:patch_fader_out
    vst1.32	{d8-d11}, [r0]
    pop	{r0}
    vld1.16	{d22-d25}, [r2 :128]!
    b	audio_apply_stereo_pan + 4

/* Playback direction's panel and display hooks (ext/direction.c).
 *
 * patch_label_* replace stock text draws: the Bits page's Reverse value and
 * popup, and the Envelope page's Loop Mode value and popup. r3 holds the text;
 * the extension's patch_label_hook may return other text (r0 kind, r1 text,
 * r2 the popup's title). Stack arguments pass through unchanged.
 *
 * patch_waveform_entry replaces the first instruction of the Sample and Loop
 * pages' waveform widget; patch_waveform_hook may change its stack arguments.
 *
 * patch_loop_two_led replaces the Loop LED 2 mode load: Ping-Pong lights it. */
.global patch_label_reverse, patch_label_reverse_popup, patch_label_loop, patch_label_loop_popup
.global patch_waveform_entry, patch_loop_two_led
.equ LABEL_REVERSE, 0
.equ LABEL_REVERSE_POPUP, 1
.equ LABEL_LOOP, 2
.equ LABEL_LOOP_POPUP, 3
.equ LABEL_SAVED_BYTES, 16              @ r0-r2, lr
.equ PANEL_MODE_LED_LOOP_FIELD, 0x28e   @ the working preset's channel Loop Mode, from its record
.equ LOOP_MODE_TWO, 2
patch_label_reverse:
    push	{r0-r2, lr}
    mov	r0, #LABEL_REVERSE
    bl	label
    b	ui_draw_proportional_text
patch_label_loop:
    push	{r0-r2, lr}
    mov	r0, #LABEL_LOOP
    bl	label
    b	ui_draw_proportional_text
patch_label_reverse_popup:
    push	{r0-r2, lr}
    mov	r0, #LABEL_REVERSE_POPUP
    bl	label
    b	ui_render_parameter_row
patch_label_loop_popup:
    push	{r0-r2, lr}
    mov	r0, #LABEL_LOOP_POPUP
    bl	label
    b	ui_render_parameter_row
/* Called with the caller's r0-r2 and lr saved above it; returns with them
 * restored and r3 the text to draw. */
label:
    movw	r12, #:lower16:patch_label_hook
    movt	r12, #:upper16:patch_label_hook
    ldr	r12, [r12]
    cmp	r12, #0
    beq	1f
    push	{r3, lr}
    mov	r1, r3
    ldr	r2, [sp, #(8 + LABEL_SAVED_BYTES)]  @ the caller's first stack argument
    blx	r12
    pop	{r3, lr}
    mov	r3, r0
1:  mov	r12, lr
    pop	{r0-r2, lr}
    bx	r12

patch_waveform_entry:
    push	{r0-r3, r12, lr}
    movw	r12, #:lower16:patch_waveform_hook
    movt	r12, #:upper16:patch_waveform_hook
    ldr	r12, [r12]
    cmp	r12, #0
    addne	r0, sp, #24                      @ the caller's stack arguments
    blxne	r12
    pop	{r0-r3, r12, lr}
    push	{r4-r11, lr}
    b	ui_draw_sample_waveform_overview + 4

patch_loop_two_led:
    ldrb	r2, [r2, #PANEL_MODE_LED_LOOP_FIELD]
    push	{r3}
    movw	r3, #:lower16:patch_led_ping_pong
    movt	r3, #:upper16:patch_led_ping_pong
    ldrb	r3, [r3]
    cmp	r3, #0
    movne	r2, #LOOP_MODE_TWO
    pop	{r3}
    b	panel_service_loop_two_led_mode + 4
