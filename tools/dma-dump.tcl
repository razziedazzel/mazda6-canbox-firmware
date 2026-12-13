# Back up the read-protected N32G432 flash: the chip's DMA can read flash under RDP L1 while the
# debugger cannot, so DMA copies 16 KB chunks into unused SRAM (0x20004000.., random power-up
# noise in the stock firmware) and we read them out over SWD. Only writes: RCC DMA clock enable,
# DMA channel 1 registers, and the SRAM buffer. Flash and option bytes are never written.
# usage: openocd -f tools/swd-pico.cfg -c "set OUTDIR <dir>; set TAG a" -f dma-dump.tcl
proc dma_copy {src dst words} {
    mww 0x40020008 0
    mww 0x40020004 0x0FFFFFFF
    mww 0x4002000C $words
    mww 0x40020010 $src
    mww 0x40020014 $dst
    mww 0x40020018 0
    mww 0x40020008 0x6AC1
    sleep 20
    return [read_memory 0x40020000 32 1]
}
init
mww 0x40021014 [expr {[read_memory 0x40021014 32 1] | 1}]
set CHUNK 0x4000
for {set a 0x08000000} {$a < 0x08020000} {incr a $CHUNK} {
    mww 0x20004000 0xA5A5A5A5
    set st [dma_copy $a 0x20004000 [expr {$CHUNK / 4}]]
    set left [read_memory 0x4002000C 32 1]
    echo [format "chunk 0x%08x  INTSTS 0x%x  left %d" $a $st $left]
    dump_image [format "%s/flash_%s_%08x.bin" $OUTDIR $TAG $a] 0x20004000 $CHUNK
}
shutdown
