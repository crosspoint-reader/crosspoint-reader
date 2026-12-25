/* The image is one block. Code is linked at its instruction-bus address and data at its
   data-bus address, with equal offsets, so one load delta fixes both. */
ENTRY(cpmEntry)
PROVIDE(CPM_BASE = 0x3D000000);
CPM_IBUS = 0x06000000;

SECTIONS
{
  .text (CPM_BASE + CPM_IBUS) : ALIGN(4)
  {
    KEEP(*(.literal.cpmEntry .text.cpmEntry))
    *(.literal .literal.* .text .text.* .gnu.linkonce.t.*)
    . = ALIGN(4);
  }
  .rodata (ALIGN(16) - CPM_IBUS) :
  {
    *(.rodata .rodata.* .srodata .srodata.* .gnu.linkonce.r.*)
    . = ALIGN(4);
    __init_array_start = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) .init_array))
    __init_array_end = .;
  }
  .data : ALIGN(16) { *(.data .data.* .sdata .sdata.* .gnu.linkonce.d.*) . = ALIGN(4); __image_end = .; }
  .bss (NOLOAD) : ALIGN(16) { *(.bss .bss.* .sbss .sbss.* .dynbss COMMON) . = ALIGN(16); __memory_end = .; }
  /DISCARD/ : { *(.eh_frame .eh_frame_hdr .gcc_except_table .gcc_except_table.* .comment .xtensa.info .xt.prop .xt.prop.* .xt.lit .xt.lit.* .init .fini .fini_array .fini_array.* .ctors .dtors .debug* .riscv.attributes) }
}
