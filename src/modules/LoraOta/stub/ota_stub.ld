/* One flash page linked at 0 (see ota_stub.c); code runs from RAM, clear of the MBR's and the bootloader's words. */
ENTRY(boot)
MEMORY
{
  PAGE0 (rx) : ORIGIN = 0, LENGTH = 4K
  RAM (rwx)  : ORIGIN = 0x20010000, LENGTH = 32K
}
SECTIONS
{
  .page0 :
  {
    KEEP(*(.vectors))
    KEEP(*(.desc))
    KEEP(*(.boot))
    . = ALIGN(4);
  } > PAGE0
  .ram :
  {
    stubRamStart = .;
    *(.text* .rodata* .data*)
    . = ALIGN(4);
    stubDataEnd = .;
  } > RAM AT > PAGE0
  stubLoad = LOADADDR(.ram);
  .bss (NOLOAD) :
  {
    *(.bss* COMMON)
    . = ALIGN(4);
    stubBssEnd = .;
  } > RAM
  stubStackTop = ORIGIN(RAM) + LENGTH(RAM);
}
