/*
 * Linker script for an AAR app, profile A32. PIE: virtual addresses are
 * offsets from 0 and the loader adds the load base and applies the
 * relocations listed in PT_DYNAMIC (spec 2.2). Two PT_LOAD segments, one RX
 * and one RW, so no segment is writable and executable, plus PT_NOTE for
 * .note.aar, PT_DYNAMIC and PT_TLS. PT_TLS describes the thread-local template
 * (.tdata and .tbss) inside the RW segment; it is empty when the app has no
 * thread-local variable, and a loader does not act on it.
 *
 * Everything the loader relocates sits in the RW segment: the init arrays,
 * .data.rel.ro and the GOT. The RX segment holds the note, the dynamic tables,
 * code and read-only data, and needs no relocation (link with -z text). The RW
 * segment starts on a 4 KiB boundary so a platform that maps pages can give
 * the two segments different permissions.
 *
 * Link with -Wl,-z,max-page-size=4096 -Wl,-z,common-page-size=4096 (mk/aar.mk
 * and cmake/aar.cmake do).
 *
 * SPDX-License-Identifier: MIT
 */
OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(aar_start)

PHDRS {
	text PT_LOAD FLAGS(5);
	data PT_LOAD FLAGS(6);
	note PT_NOTE FLAGS(4);
	dyn  PT_DYNAMIC FLAGS(4);
	tls  PT_TLS FLAGS(4);
}

SECTIONS {
	. = 0;

	/*
	 * The note and the dynamic table come first, right after the ELF and
	 * program headers, so a launcher that checks an image before it loads it
	 * (AARProbeFile) finds them in the first block of the file. The
	 * relocation tables end the segment, where a packer can cut them off.
	 */
	.note.aar : {
		KEEP(*(.note.aar))
	} :text :note

	.dynamic : { *(.dynamic) } :text :dyn

	.dynsym : { *(.dynsym) } :text
	.dynstr : { *(.dynstr) } :text
	.hash : { *(.hash) } :text
	.gnu.hash : { *(.gnu.hash) } :text

	.text : {
		*(.text.aar_start)
		*(.text .text.*)
	} :text

	.rodata : {
		*(.rodata .rodata.*)
		/* The alignment of the TLS segment, for libaar/src/threads.c. As a
		 * constant here it needs no relocation. */
		. = ALIGN(4);
		PROVIDE_HIDDEN(__aar_tls_align = .);
		LONG(MAX(ALIGNOF(.tdata), ALIGNOF(.tbss)))
	} :text

	/*
	 * Keep either GNU ld's .rel.dyn or a toolchain's .rela.dyn so
	 * --gc-sections cannot drop the loader-visible relocation records.
	 */
	.rel.dyn : {
		KEEP(*(.rel.dyn))
		KEEP(*(.rel.plt))
		KEEP(*(.rela.dyn))
		KEEP(*(.rela.plt))
	} :text

	. = ALIGN(4096);

	.preinit_array : {
		PROVIDE_HIDDEN(__preinit_array_start = .);
		KEEP(*(.preinit_array))
		PROVIDE_HIDDEN(__preinit_array_end = .);
	} :data

	.init_array : {
		PROVIDE_HIDDEN(__init_array_start = .);
		KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
		KEEP(*(.init_array .ctors))
		PROVIDE_HIDDEN(__init_array_end = .);
	} :data

	.fini_array : {
		PROVIDE_HIDDEN(__fini_array_start = .);
		KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
		KEEP(*(.fini_array .dtors))
		PROVIDE_HIDDEN(__fini_array_end = .);
	} :data

	.data.rel.ro : {
		*(.data.rel.ro .data.rel.ro.*)
	} :data

	.got : {
		*(.got .got.plt .igot.plt)
	} :data

	/*
	 * Thread-local storage, ARM variant 1: a thread pointer points to an
	 * 8-byte TCB, and the thread's block (.tdata, then .tbss) follows at the
	 * TCB size rounded up to the segment's alignment. .tdata is the template
	 * that libaar copies into each block; .tbss takes no room in the image.
	 * The link resolves every thread-local access to a constant offset from
	 * the thread pointer (-ftls-model=local-exec), so no TLS relocation
	 * reaches the loader.
	 */
	.tdata : {
		PROVIDE_HIDDEN(__aar_tdata_start = .);
		*(.tdata .tdata.* .gnu.linkonce.td.*)
		PROVIDE_HIDDEN(__aar_tdata_end = .);
	} :data :tls

	.tbss : {
		PROVIDE_HIDDEN(__aar_tbss_start = .);
		*(.tbss .tbss.* .gnu.linkonce.tb.*)
		*(.tcommon)
		PROVIDE_HIDDEN(__aar_tbss_end = .);
	} :data :tls

	.data : {
		*(.data .data.*)
	} :data

	.bss : {
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(16);
	} :data

	/DISCARD/ : {
		*(.interp)
		*(.comment)
		*(.note.GNU-stack)
		*(.note.gnu.*)
		/* Apps disable unwinding; unwinder archives carry absolute relocs. */
		*(.ARM.exidx*)
		*(.ARM.extab*)
		*(.eh_frame*)
	}
}
