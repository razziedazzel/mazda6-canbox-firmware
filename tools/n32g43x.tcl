# OpenOCD Tcl helpers for the Nations N32G432 in the RZ-MZD05 CAN box (no OpenOCD driver exists
# for the N32G43x family; the posted N32G45x driver refuses this chip, dev id 0x432).
# Register sequences copied from the Nations SDK (n32g43x_flash.c: FLASH_Unlock,
# FLASH_ReadOutProtectionL1(DISABLE), FLASH_EraseOnePage, FLASH_ProgramWord).
#
#   n32_info                 read-only: DBG_ID, option bytes, FLASH_OB, RDP state
#   n32_rdp_off              ONE-WAY on a protected chip: option erase + RDP1 = 0xA5 -> the chip
#                            mass-erases main flash. Then POWER-CYCLE. Never touches RDP2 (0x1FFFF810).
#   n32_write FILE [ADDR]    halt, erase the pages FILE covers, program 32-bit words, verify, reset
#
# Flash registers (FLASH_R_BASE 0x40022000)
set N32_KEYR   0x40022004
set N32_OPTKEY 0x40022008
set N32_STS    0x4002200C
set N32_CTRL   0x40022010
set N32_ADD    0x40022014
set N32_OB     0x4002201C
set N32_KEY1   0x45670123
set N32_KEY2   0xCDEF89AB
set N32_PAGE   0x800

proc n32_rd {a} { return [read_memory $a 32 1] }

proc n32_wait {what {ms 5000}} {
    global N32_STS
    set t0 [clock milliseconds]
    while {[expr {[n32_rd $N32_STS] & 1}]} {
        if {[clock milliseconds] - $t0 > $ms} { error "$what: flash still BUSY after $ms ms" }
    }
    set s [n32_rd $N32_STS]
    if {$s & 0x5C} { error [format "%s: FLASH_STS error 0x%02x (PGERR 04 PVERR 08 WRPERR 10 EVERR 40)" $what $s] }
}

proc n32_unlock_ctrl {} {
    global N32_KEYR N32_OPTKEY N32_KEY1 N32_KEY2 N32_CTRL N32_STS
    # Flash erase/program needs the 8 MHz HSI running (after reset the chip is on MSI with HSI
    # off, and an erase then sits BUSY forever). RCC_CTRL bit0 HSIEN, bit1 HSIRDF.
    mww 0x40021000 [expr {[n32_rd 0x40021000] | 1}]
    set t0 [clock milliseconds]
    while {!([n32_rd 0x40021000] & 2)} {
        if {[clock milliseconds] - $t0 > 500} { error "HSI did not start" }
    }
    mww $N32_KEYR $N32_KEY1
    mww $N32_KEYR $N32_KEY2
    mww $N32_OPTKEY $N32_KEY1
    mww $N32_OPTKEY $N32_KEY2
    mww $N32_STS 0x7C
    echo [format "  FLASH_CTRL after keys = 0x%08x (LOCK 0x80 must be clear)" [n32_rd $N32_CTRL]]
    if {[n32_rd $N32_CTRL] & 0x80} { error "flash controller still LOCKED" }
}

proc n32_info {} {
    global N32_OB
    set id [n32_rd 0xE0042000]
    echo [format "DBG_ID 0x%08x  dev 0x%03x" $id [expr {(($id >> 4) & 0xff0) | (($id >> 20) & 0xf)}]]
    echo [format "OB 0x1FFFF800 = 0x%08x   0x1FFFF810 = 0x%08x" [n32_rd 0x1FFFF800] [n32_rd 0x1FFFF810]]
    set ob [n32_rd $N32_OB]
    echo [format "FLASH_OB 0x%08x  RDP1 %s  RDP2 %s" $ob [expr {($ob & 2) ? "ON" : "off"}] [expr {($ob & 0x80000000) ? "ON (PERMANENT)" : "off"}]]
}

proc n32_rdp_off {} {
    global N32_CTRL N32_STS N32_OB
    set ob [n32_rd $N32_OB]
    if {$ob & 0x80000000} { error "RDP2 is set: chip is permanently locked, nothing to do" }
    set user [expr {($ob & 0x1C) << 14}]
    echo [format "FLASH_OB 0x%08x -> USER bits 0x%08x kept" $ob $user]
    n32_unlock_ctrl
    # 1) erase the option bytes
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] | 0x20}]
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] | 0x40}]
    n32_wait "option erase" 20000
    mww $N32_STS 0x7C
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] & ~0x20}]
    # 2) program USER_RDP word: RDP1 = 0xA5 (unprotected) | USER
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] | 0x10}]
    mww 0x1FFFF800 [expr {0xA5 | $user}]
    n32_wait "option program" 20000
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] & ~0x10}]
    echo [format "OB word now 0x%08x (expect ..A5). POWER-CYCLE the box, then run n32_info." [n32_rd 0x1FFFF800]]
}

proc n32_write {file {addr 0x08000000}} {
    global N32_CTRL N32_ADD N32_PAGE
    reset halt
    set size [file size $file]
    set fh [open $file rb]
    set data [read $fh]
    close $fh
    # NOTE: Jim Tcl's [string length] counts UTF-8 characters, not bytes, so loop on the file size.
    if {$size % 4} { error "image size $size is not a multiple of 4 (pad it)" }
    n32_unlock_ctrl
    # erase every page the image touches
    for {set p [expr {$addr & ~($N32_PAGE - 1)}]} {$p < $addr + $size} {incr p $N32_PAGE} {
        mww $N32_CTRL [expr {[n32_rd $N32_CTRL] | 0x02}]
        mww $N32_ADD $p
        mww $N32_CTRL [expr {[n32_rd $N32_CTRL] | 0x40}]
        n32_wait [format "erase 0x%08x" $p]
        mww $N32_CTRL [expr {[n32_rd $N32_CTRL] & ~0x02}]
    }
    echo [format "erased %d pages" [expr {($size + $N32_PAGE - 1) / $N32_PAGE}]]
    # program 32-bit words (half-word writes fault on this flash)
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] | 0x01}]
    for {set i 0} {$i < $size} {incr i 4} {
        if {[binary scan $data @${i}iu w] != 1} { error "could not read word at offset $i" }
        if {$w != 0xFFFFFFFF} {
            mww [expr {$addr + $i}] $w
            n32_wait [format "program 0x%08x" [expr {$addr + $i}]]
        }
        if {$i % 2048 == 0} { echo [format "  0x%08x" [expr {$addr + $i}]] }
    }
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] & ~0x01}]
    mww $N32_CTRL [expr {[n32_rd $N32_CTRL] | 0x80}]
    verify_image $file $addr bin
    # Do NOT just "reset run" here: that is a core-only reset, and the flash instruction cache
    # still holds the OLD code -> HardFault in stale code (seen 2026-12-13). flash.sh follows up
    # with a hardware NRST pulse (canbox-swd-pico-reset.cfg), which clears it.
    echo "verified"
}
