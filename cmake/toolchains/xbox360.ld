/*
 * "app.lds" of libxenon with two fixes that C++ needs:
 *  - Pointers to static constructors are referenced only by the symbols around them, so `--gc-sections` would remove
 *    all of them without KEEP()
 *  - Constructors with a priority (".ctors.NNNNN") weren't in the list, so nothing called them, and libstdc++ uses one
 *    to initialize its streams. The list is called from the end, so they are sorted behind the others.
 */
ENTRY(_start)
SECTIONS
{
	. = 0x80000000;
	.text : { KEEP(*(.except*)) KEEP(*(.pagetable)) pagetable_end = .; KEEP(*(.init*)) KEEP(*(.fini*)) *(.text*) }
	.elfldr : { elfldr_start = .; KEEP(*(.elfldr)) elfldr_end = .; }

	.data : { *(.data*) }
	.sdata : { *(.sdata*) }
	.rodata : { *(.rodata*) }

	.ctors : {
		__CTOR_LIST__ = .;
		KEEP(*crtbegin.o(.ctors))
		KEEP(*(EXCLUDE_FILE(*crtend.o) .ctors))
		KEEP(*(SORT(.ctors.*)))
		KEEP(*crtend.o(.ctors))
		__CTOR_END__ = .;
	}
	.dtors : {
		__DTOR_LIST__ = .;
		KEEP(*crtbegin.o(.dtors))
		KEEP(*(EXCLUDE_FILE(*crtend.o) .dtors))
		KEEP(*(SORT(.dtors.*)))
		KEEP(*crtend.o(.dtors))
		__DTOR_END__ = .;
	}

	.eh_frame_hdr : { *(.eh_frame_hdr) }
	.eh_frame ALIGN(0x4) : { PROVIDE(__eh_frame_start = .); KEEP(*(.eh_frame)) LONG(0); }
	.gcc_except_table : { *(.gcc_except_table .gcc_except_table.*) }

	bss_start = .;
	.bss : { *(.bss.beginning.lower); *(.bss.beginning.upper); *(.bss*) *(COMMON) }
	.sbss : { *(.sbss .sbss.*) *(.scommon) }
	bss_end = .;

	heap_begin = .;
	. = 0x9E000000;
	__libc_stack_end = .;
	heap_end = .;
	. = 0xa0000000;
}
