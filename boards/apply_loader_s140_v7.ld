/* The nRF52 apply loader (src/loader/nrf52/, docs/contract/LORA_UPDATES.md "The nRF52 apply loader"), on an nRF52840 with
   the S140 v7 SoftDevice. The stock bootloader starts it as the application, at 0x27000; the main image is linked above it
   (boards/nrf52840_s140_v7_floor_eb_loader.ld, at 0x29000). A self-contained script: no framework, no heap, no C++
   constructors.

   FLASH is the loader's whole room, 8 KB: a loader that grows past 0x29000 fails the link here ("region FLASH overflowed"),
   so it can never be written over the main image's first page. src/helpers/updates/UpdLoaderBoot.h names the same
   addresses, and bin/mecon_loader.py checks the built hex against them again before it joins the two images.

   RAM is a window at the top of the part, below the initial stack pointer: the SoftDevice's and the MBR's RAM at the
   bottom, the bootloader's double-reset word (0x20007F7C) and the main image's .noinit breadcrumb (after its .bss) are all
   below it and left alone. The main image's startup reinitialises everything the loader used. */

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x27000, LENGTH = 0x2000
  RAM (rwx)   : ORIGIN = 0x2003A000, LENGTH = 0x20040000 - 0x2003A000
}

ENTRY(Loader_Reset)

SECTIONS
{
  .text :
  {
    KEEP(*(.loader_vectors))
    *(.text*)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH

  /* Nothing in the loader needs unwinding tables or constructors; any that appear are kept (and counted) rather than
     silently dropped. */
  .ARM.exidx :
  {
    *(.ARM.exidx*)
  } > FLASH

  .init_array :
  {
    __init_array_start = .;
    KEEP(*(.init_array*))
    __init_array_end = .;
  } > FLASH

  .data :
  {
    . = ALIGN(4);
    __data_start = .;
    *(.data*)
    . = ALIGN(4);
    __data_end = .;
  } > RAM AT > FLASH
  __data_load = LOADADDR(.data);

  .bss (NOLOAD) :
  {
    . = ALIGN(4);
    __bss_start = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    __bss_end = .;
  } > RAM

  __stack_top = ORIGIN(RAM) + LENGTH(RAM);
  __loader_end = __data_load + SIZEOF(.data);

  /DISCARD/ :
  {
    *(.ARM.attributes)
    *(.comment)
  }
}

ASSERT(loader_vectors == ORIGIN(FLASH), "the loader's vector table is not at 0x27000, where the bootloader starts the application")
ASSERT(__loader_end <= 0x29000, "the loader passes 0x29000, the main image's first byte")
ASSERT(__init_array_end == __init_array_start, "the loader has static constructors: its startup does not run them")
ASSERT(__bss_end + 0x1000 <= __stack_top, "the loader leaves less than 4 KB of stack")
