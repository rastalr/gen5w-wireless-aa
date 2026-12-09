/* SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Compact layout for the liblinux-head-unit.so code cave.  String literals
 * from the C shim are merged into .text so `objcopy -j .text` carries them
 * into the appended PT_LOAD; no .rodata page is left outside the segment.
 */
SECTIONS
{
  . = 0x300000;
  .text : {
    *(.text .text.*)
    *(.rodata .rodata.*)
    *(.data .data.*)
  }
  .bss : {
    *(.bss .bss.*)
    *(COMMON)
  }
}
