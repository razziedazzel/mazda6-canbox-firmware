# Stock RZ-MZD05 firmware backup (2026-12-13)

Read out of the read-protected chip by the chip's own DMA (the debugger can't read flash under
RDP L1, but DMA memory-to-memory can): `../tools/dma-dump.tcl`. Two full passes, byte-identical.

- `rz-mzd05-V0113-full-flash-128k.bin`: all 128 KB from 0x08000000. Restoring stock = write this
  whole file at 0x08000000, then optionally set RDP1 again.
- `bootloader-IAP-RZ-00-0002-0x08000000.bin`: 10 KB IAP bootloader (the box's UART updater).
- `app-MZD-RZ-05-0113-0x08002800.bin`: the application (vector table at 0x08002800, VTOR confirms).
- Option bytes before the wipe: 0x1FFFF800 = `f807ff00` (RDP1 on, USER 0x07),
  0x1FFFF810 = `ffffffff` (RDP2 off; nBOOT0/nBOOT1/nSWBOOT0 = 1, BOR_LEV = 7).
- Chip: Nations **N32G432** (DBG_ID 0x31244317, dev 0x432), 32 KB SRAM, 128 KB flash. NOT an N32G45x.
