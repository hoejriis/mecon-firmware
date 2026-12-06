/* Linker script to configure memory regions. */

SEARCH_DIR(.)
GROUP(-lgcc -lc -lnosys)

MEMORY
{
  /* The Wio Tracker L1 Repeater and Room server: the image ends below 0xEB000. 0xEB000 is the security floor's page and 0xEC000 the
     provisioned marker's, so the linker fails a build that would reach them. */
  FLASH (rx)     : ORIGIN = 0x27000, LENGTH = 0xEB000 - 0x27000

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

INCLUDE "nrf52_common.ld"
