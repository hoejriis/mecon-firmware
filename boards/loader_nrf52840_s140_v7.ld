/* The nRF52 apply loader (src/loader/nrf52, env WioTrackerL1_loader): 20 KB at 0x27000, the application base the stock
   bootloader starts behind the S140 v7 SoftDevice. Main is linked above it (nrf52840_s140_v7_loader_main.ld). The link
   fails when the loader would pass 0x2C000. RAM from 0x20006000 as main's: the loader runs before main and leaves nothing
   there that main reads; its stack is at the top of RAM. */

MEMORY
{
  FLASH (rx) : ORIGIN = 0x27000, LENGTH = 0x5000
  RAM (rwx)  : ORIGIN = 0x20006000, LENGTH = 0x20040000 - 0x20006000
}

ENTRY(Ldr_Reset)

SECTIONS
{
  .text :
  {
    KEEP(*(.isr_vector))
    *(.text*)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH

  .ARM.exidx :
  {
    *(.ARM.exidx*)
  } > FLASH

  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start__ = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array))
    PROVIDE_HIDDEN(__init_array_end__ = .);
    . = ALIGN(4);
  } > FLASH

  .data :
  {
    __data_start__ = .;
    *(.data*)
    . = ALIGN(4);
    __data_end__ = .;
  } > RAM AT > FLASH
  __data_load__ = LOADADDR(.data);

  .bss (NOLOAD) :
  {
    __bss_start__ = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    __bss_end__ = .;
  } > RAM

  __stack_top__ = ORIGIN(RAM) + LENGTH(RAM);
}

ASSERT(LOADADDR(.data) + SIZEOF(.data) <= ORIGIN(FLASH) + LENGTH(FLASH), "the loader passes 0x2C000")
