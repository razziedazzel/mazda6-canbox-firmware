# Mazda 6 GH CAN box firmware (Raise RZ-MZD05 board, Nations N32G432 LQFP-48)
#   make          -> build/canbox.bin      app (linked at 0x08002000; the OTA update file)
#                    build/boot.bin        bootloader (0x08000000, 8 KB; SWD only)
#                    build/canbox-full.bin bootloader + app + app record: the one-time SWD image
#   make test     -> PC unit tests of the portable core + the bootloader protocol
TOOLCHAIN ?= $(HOME)/tools/xpack-arm-none-eabi-gcc-13.3.1-1.1/bin/arm-none-eabi-
CC      = $(TOOLCHAIN)gcc
OBJCOPY = $(TOOLCHAIN)objcopy
SIZE    = $(TOOLCHAIN)size

V   = vendor/nations
B   = build
# sanitizers only if the libs are installed (dnf install libasan libubsan)
SANITIZE ?= $(shell echo "int main(void){return 0;}" | cc -x c - -fsanitize=address,undefined -o /dev/null 2>/dev/null && echo -fsanitize=address,undefined)

CORE_SRC = src/core/app.c src/core/raise.c src/core/swc.c src/core/mazda.c src/core/tpms.c src/core/report.c
BOARD_SRC = src/board/board.c src/board/main.c
BOOT_SRC = src/boot/bl_main.c src/boot/blcore.c src/boot/crc32.c src/core/raise.c src/board/board.c
SYSTEM_C = $(V)/cmsis/device/system_n32g43x.c
VENDOR_SRC = $(V)/periph/src/misc.c $(V)/periph/src/n32g43x_rcc.c $(V)/periph/src/n32g43x_gpio.c \
	$(V)/periph/src/n32g43x_can.c $(V)/periph/src/n32g43x_usart.c $(V)/periph/src/n32g43x_adc.c \
	$(V)/periph/src/n32g43x_iwdg.c $(V)/periph/src/n32g43x_flash.c
STARTUP = $(V)/cmsis/device/startup_n32g43x_gcc.s

# 24 MHz crystal used directly as SYSCLK (no PLL): APB1 = APB2 = 24 MHz, flash 0 wait states.
# (system_n32g43x.c: SYSCLK_USE_HSE = 2)
DEFS = -DN32G43X -DUSE_STDPERIPH_DRIVER -DHSE_VALUE=24000000 \
	-DSYSCLK_SRC=SYSCLK_USE_HSE -DSYSCLK_FREQ=24000000

INC = -Isrc/core -Isrc/board -Isrc/boot -I$(V)/cmsis/core -I$(V)/cmsis/device -I$(V)/periph/inc
MCU = -mcpu=cortex-m4 -mthumb -mfloat-abi=soft
CFLAGS = $(MCU) $(DEFS) $(INC) -Os -g3 -std=c99 -Wall -Wextra -Wno-unused-parameter \
	-ffunction-sections -fdata-sections -fno-common
VENDOR_CFLAGS = $(filter-out -Wall -Wextra,$(CFLAGS)) -w
LDFLAGS = $(MCU) -T src/board/n32g43x_canbox.ld -Wl,--gc-sections -Wl,-Map=$@.map \
	--specs=nano.specs --specs=nosys.specs -nostartfiles

all: $(B)/canbox.bin $(B)/boot.bin $(B)/canbox-full.bin

$(B)/v/.built: $(VENDOR_SRC) src/board/n32g43x_conf.h
	@mkdir -p $(B)/v
	@for f in $(VENDOR_SRC); do $(CC) $(VENDOR_CFLAGS) -c $$f -o $(B)/v/$$(basename $$f .c).o || exit 1; done
	@touch $@


# app: vector table at 0x08002000 (SystemInit sets VTOR from VECT_TAB_OFFSET)
$(B)/canbox.elf: $(CORE_SRC) $(BOARD_SRC) $(SYSTEM_C) $(B)/v/.built $(STARTUP) src/board/*.h src/core/*.h src/boot/bootctl.h src/board/n32g43x_canbox.ld
	$(CC) $(VENDOR_CFLAGS) -DVECT_TAB_OFFSET=0x2000 -c $(SYSTEM_C) -o $(B)/system_app.o
	$(CC) $(CFLAGS) $(CORE_SRC) $(BOARD_SRC) $(B)/system_app.o $(B)/v/*.o $(STARTUP) $(LDFLAGS) -o $@
	$(SIZE) $@

$(B)/boot.elf: $(BOOT_SRC) $(SYSTEM_C) $(B)/v/.built $(STARTUP) src/boot/*.h src/board/*.h src/core/raise.h src/core/hal.h src/boot/n32g43x_boot.ld
	$(CC) $(VENDOR_CFLAGS) -DVECT_TAB_OFFSET=0x0 -c $(SYSTEM_C) -o $(B)/system_boot.o
	$(CC) $(CFLAGS) $(BOOT_SRC) $(B)/system_boot.o $(B)/v/*.o $(STARTUP) $(subst src/board/n32g43x_canbox.ld,src/boot/n32g43x_boot.ld,$(LDFLAGS)) -o $@
	$(SIZE) $@

$(B)/canbox-full.bin: $(B)/boot.bin $(B)/canbox.bin tools/mkimage.py
	python3 tools/mkimage.py $(B)/boot.bin $(B)/canbox.bin $@

$(B)/%.bin: $(B)/%.elf
	$(OBJCOPY) -O binary $< $@
	$(OBJCOPY) -O ihex $< $(B)/$*.hex
	@ls -l $@

test: $(B)/test_core $(B)/test_boot
	./$(B)/test_core
	./$(B)/test_boot

$(B)/bl_sim: test/bl_sim.c src/boot/blcore.c src/boot/crc32.c src/core/raise.c src/boot/*.h
	@mkdir -p $(B)
	cc -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra -Wno-unused-parameter -g -Isrc/core -Isrc/boot test/bl_sim.c src/boot/blcore.c src/boot/crc32.c src/core/raise.c -o $@

# end-to-end: tools/ota.py against the real protocol code (clean line, then 1 byte lost in 700)
test-ota: $(B)/bl_sim $(B)/canbox.bin
	python3 tools/ota.py --pipe "$(B)/bl_sim" update $(B)/canbox.bin
	cmp -n $$(stat -c %s $(B)/canbox.bin) -i 0:8192 $(B)/canbox.bin $(B)/bl_sim_flash.bin && echo "flash matches"
	python3 tools/ota.py --pipe "$(B)/bl_sim 700" update $(B)/canbox.bin

# the radio side: the Car app's BoxUpdater.java against the same simulator (clean line + lossy line)
JSIM = $(B)/jsim
test-ota-java: $(B)/bl_sim $(B)/canbox.bin
	@mkdir -p $(JSIM)
	/opt/jdk/bin/javac -d $(JSIM) ../apps/car/src/com/mazda/car/BoxUpdater.java ../apps/car/test/BoxUpdaterSim.java
	/opt/jdk/bin/java -cp $(JSIM) com.mazda.car.BoxUpdaterSim $(B)/bl_sim $(B)/canbox.bin
	cmp -n $$(stat -c %s $(B)/canbox.bin) -i 0:8192 $(B)/canbox.bin $(B)/bl_sim_flash.bin && echo "flash matches"
	/opt/jdk/bin/java -cp $(JSIM) com.mazda.car.BoxUpdaterSim "$(B)/bl_sim 500" $(B)/canbox.bin

$(B)/test_boot: test/test_boot.c src/boot/blcore.c src/boot/crc32.c src/core/raise.c src/boot/*.h src/core/raise.h
	@mkdir -p $(B)
	cc -std=c99 -Wall -Wextra -Wno-unused-parameter -g $(SANITIZE) -Isrc/core -Isrc/boot test/test_boot.c src/boot/blcore.c src/boot/crc32.c src/core/raise.c -o $@

$(B)/test_core: test/test_core.c $(CORE_SRC) src/core/*.h
	@mkdir -p $(B)
	cc -std=c99 -Wall -Wextra -Wno-unused-parameter -g $(SANITIZE) -Isrc/core test/test_core.c $(CORE_SRC) -o $@

clean:
	rm -rf $(B)

.PHONY: all test test-ota test-ota-java clean
