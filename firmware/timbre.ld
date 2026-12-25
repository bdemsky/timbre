/* SPDX-License-Identifier: GPL-3.0-only */
/* Placement specification for independent review. No header, checksum or
 * output generation here. A metadata provider is separately required. */
OUTPUT_ARCH(riscv)
ENTRY(timbre_first)
MEMORY {
    program (rx) : ORIGIN = 0x48000000, LENGTH = 0x36000
    runtime (rx) : ORIGIN = 0x2000, LENGTH = 0xb600
    localram (rw) : ORIGIN = 0x102000, LENGTH = 0x3d000
}
SECTIONS {
    .first 0x48000000 : { KEEP(*(.timbre.first)) } >program
    .metadata 0x48000004 : { KEEP(*(.timbre.metadata)) } >program
    .rescue 0x48000060 : { KEEP(*(.timbre.rescue)) } >program
    .after : { KEEP(*(.timbre.after)) } >program
    .secondary 0x48001000 : { KEEP(*(.timbre.secondary)) } >program
    .normal 0x48001010 : { KEEP(*(.timbre.normal)) } >program
    .text 0x48002000 : { *(.text) *(.text.*) } >program
    .island ALIGN(4) : { KEEP(*(.timbre.local)) } >program
    .constant ALIGN(16) : { *(.rodata .rodata.* .srodata .srodata.*) KEEP(*(.timbre.stamp)) . = ALIGN(4); } >program
    .payload ALIGN(4) : { KEEP(*(.timbre.load)) } >program
    .hot 0x2000 : { *(.timbre.hot) . = ALIGN(4); } >runtime AT>program
    /* Final RVC alignment can differ from the relocatable end marker. */
    runtime_end = ADDR(.hot) + SIZEOF(.hot);
    runtime_flash_end = LOADADDR(.hot) + SIZEOF(.hot);
    .adc ALIGN(runtime_flash_end, 16) : { KEEP(*(.timbre.adc)) } >program
    ASSERT(SIZEOF(.adc)==0 || (SIZEOF(.adc)==8192 && ADDR(.adc)%16==0), "ADC coefficients")
    program_end = SIZEOF(.adc) ? ADDR(.adc) + SIZEOF(.adc) : runtime_flash_end;
    ASSERT(SIZEOF(.hot)==0 || (SIZEOF(.payload)==4 && SIZEOF(.hot)<=0xb600 && SIZEOF(.hot)%4==0), "runtime extent")
    ASSERT(DEFINED(runtime_load) ? runtime_load==LOADADDR(.hot) : SIZEOF(.hot)==0, "runtime source")
    ASSERT(DEFINED(runtime_end) ? runtime_end==ADDR(.hot)+SIZEOF(.hot) : SIZEOF(.hot)==0, "runtime end")
    timbre_length = ABSOLUTE(program_end - ORIGIN(program));
    .data : { *(.data .data.* .sdata .sdata.* .tdata .tdata.*) } >localram
    .bss 0x102000 (NOLOAD) : { *(.bss .bss.* .sbss .sbss.* COMMON) } >localram
    /DISCARD/ : { *(.eh_frame .comment .note.*) }
    ASSERT(SIZEOF(.first)==4 && SIZEOF(.metadata)==92, "missing entry or metadata")
    ASSERT(SIZEOF(.rescue)==1080 && SIZEOF(.after)==8, "guard extent")
    ASSERT(timbre_mask==0x48000060 && timbre_after==0x48000498, "rescue drift")
    ASSERT(timbre_secondary==0x48001000 && SIZEOF(.secondary)==4, "secondary drift")
    ASSERT(spv5048_normal==0x48001010 && SIZEOF(.normal)<=4080, "normal drift")
    ASSERT(spv_island==ADDR(.island) && spv_island_end==ADDR(.island)+SIZEOF(.island), "copy extent")
    ASSERT(SIZEOF(.island)>0 && SIZEOF(.island)<=4096, "ILM")
    ASSERT(SIZEOF(.data)==0 && ADDR(.bss)+SIZEOF(.bss)<=0x13f000, "RAM")
    ASSERT(ADDR(.bss)+SIZEOF(.bss)<=0x13ef80, "diagnostic scratch")
    ASSERT(ADDR(.bss)==0x102000 && ADDR(.bss)+SIZEOF(.bss)<=0x118000, "RAM cleared at startup")
    ASSERT(program_end<=0x48036000, "reserved tail")
}
