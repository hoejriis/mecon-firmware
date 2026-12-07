/* Linker script to configure memory regions. */

SEARCH_DIR(.)
GROUP(-lgcc -lc -lnosys)

MEMORY
{
  /* The Wio Tracker L1 Repeater in the loader layout (docs/contract/LORA_UPDATES.md, "The nRF52 apply loader"): the apply
     loader takes 0x27000-0x29000 (boards/apply_loader_s140_v7.ld), and this main image starts above it. It ends below
     0xEA000, the loader's record page; 0xEB000 is the security floor's page and 0xEC000 the provisioned marker's, so the
     linker fails a build that would reach any of them. */
  FLASH (rx)     : ORIGIN = 0x29000, LENGTH = 0xEA000 - 0x29000

  /* SRAM required by Softdevice depend on
   * - Attribute Table Size (Number of Services and Characteristics)
   * - Vendor UUID count
   * - Max ATT MTU
   * - Concurrent connection peripheral + central + secure links
   * - Event Len, HVN queue, Write CMD queue
   */ 
  RAM (rwx) :  ORIGIN = 0x20006000, LENGTH = 0x20040000 - 0x20006000
}

SECTIONS
{
  . = ALIGN(4);
  .svc_data :
  {
    PROVIDE(__start_svc_data = .);
    KEEP(*(.svc_data))
    PROVIDE(__stop_svc_data = .);
  } > RAM
  
  .fs_data :
  {
    PROVIDE(__start_fs_data = .);
    KEEP(*(.fs_data))
    PROVIDE(__stop_fs_data = .);
  } > RAM
} INSERT AFTER .data;

/* RAM that the startup code neither zeroes nor loads: the hang breadcrumb (src/helpers/HangCrumb.h) is kept here so that a
   watchdog reset leaves it. After .bss, so it is outside both the range copied from flash and the range cleared. */
SECTIONS
{
  .noinit (NOLOAD) :
  {
    . = ALIGN(4);
    KEEP(*(.noinit*))
    . = ALIGN(4);
  } > RAM
} INSERT AFTER .bss;

/* The self-described image (docs/contract/LORA_UPDATES.md): the vector table, then the 8-byte descriptor from
   src/helpers/MeconImageDesc.cpp, first in flash. The descriptor must sit at image start + 0x200 (the loader reads it
   there), so a vector table of any other size fails the link. bin/mecon_image.py writes its length after the link. */
SECTIONS
{
  .mecon_head :
  {
    KEEP(*(.isr_vector))
    KEEP(*(.mecon_img_desc))
  } > FLASH
} INSERT BEFORE .text;

ASSERT(mecon_img_desc == ORIGIN(FLASH) + 0x200, "the image descriptor is not at image start + 0x200: the vector table is not 512 bytes")

INCLUDE "nrf52_common.ld"
