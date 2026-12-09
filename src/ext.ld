OUTPUT_ARCH(arm)
ENTRY(extension_header)
INCLUDE stock_abi.ld
INCLUDE overlay.ld
SECTIONS
{
    . = 0x9b010000;
    .extension : {
        KEEP(*(.extension_header))
        . = ALIGN(64);
        timelock_events_start = .;   /* Time Lock's event code, preloaded before each event */
        *(.text.timelock_events)
        timelock_events_end = .;
        . = ALIGN(64);
        direction_code_start = .;    /* the direction hook, preloaded each frame */
        *(.text.direction_audio)
        direction_code_end = .;
        . = ALIGN(64);
        pool_code_start = .;         /* the voice pool's audio code, kept warm while Poly is on */
        *(.text.pool_audio)
        pool_code_end = .;
        *(.text*) *(.rodata*) *(.data*)
        . = ALIGN(8);
    }
    .bss (NOLOAD) : { *(.bss*) *(COMMON) . = ALIGN(8); }
    /* The mix effects' delay and reverb memory, above the sector cache in
     * DDR that no stock code addresses; not part of the file or its BSS. */
    .mix_ram 0x9b400000 (NOLOAD) : { *(.mix_ram) }
    /* The voice pool's kernel bank, after it in the same megabyte; built at init. */
    .pool_bank ALIGN(64) (NOLOAD) : { *(.pool_bank) }
    /DISCARD/ : { *(.comment) *(.ARM.attributes) *(.ARM.exidx*) *(.ARM.extab*) }
}
ASSERT(ADDR(.extension) == 0x9b010000, "extension base moved")
ASSERT(ADDR(.bss) + SIZEOF(.bss) <= 0x9b100000, "extension exceeds its reserved range")
ASSERT(ADDR(.pool_bank) + SIZEOF(.pool_bank) <= 0x9b500000, "mix and pool memory exceed their megabyte")
