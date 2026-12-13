# Mazda 6 GH CAN box firmware (Raise RZ-MZD05 board, Nations N32G432 LQFP-48)
#   make          -> build/canbox.elf/.bin/.hex (production)
#   make test     -> PC unit tests of the portable core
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
VENDOR_SRC = $(V)/cmsis/device/system_n32g43x.c \
	$(V)/periph/src/misc.c $(V)/periph/src/n32g43x_rcc.c $(V)/periph/src/n32g43x_gpio.c \
	$(V)/periph/src/n32g43x_can.c $(V)/periph/src/n32g43x_usart.c $(V)/periph/src/n32g43x_adc.c \
	$(V)/periph/src/n32g43x_iwdg.c $(V)/periph/src/n32g43x_flash.c
STARTUP = $(V)/cmsis/device/startup_n32g43x_gcc.s

# 24 MHz crystal used directly as SYSCLK (no PLL): APB1 = APB2 = 24 MHz, flash 0 wait states.
# (system_n32g43x.c: SYSCLK_USE_HSE = 2)
DEFS = -DN32G43X -DUSE_STDPERIPH_DRIVER -DHSE_VALUE=24000000 \
	-DSYSCLK_SRC=SYSCLK_USE_HSE -DSYSCLK_FREQ=24000000

INC = -Isrc/core -Isrc/board -I$(V)/cmsis/core -I$(V)/cmsis/device -I$(V)/periph/inc
MCU = -mcpu=cortex-m4 -mthumb -mfloat-abi=soft
CFLAGS = $(MCU) $(DEFS) $(INC) -Os -g3 -std=c99 -Wall -Wextra -Wno-unused-parameter \
	-ffunction-sections -fdata-sections -fno-common
VENDOR_CFLAGS = $(filter-out -Wall -Wextra,$(CFLAGS)) -w
LDFLAGS = $(MCU) -T src/board/n32g43x_canbox.ld -Wl,--gc-sections -Wl,-Map=$@.map \
	--specs=nano.specs --specs=nosys.specs -nostartfiles

all: $(B)/canbox.bin


$(B)/canbox.elf: $(CORE_SRC) $(BOARD_SRC) $(VENDOR_SRC) $(STARTUP) src/board/*.h src/core/*.h src/board/n32g43x_canbox.ld
	@mkdir -p $(B)/v
	@for f in $(VENDOR_SRC); do $(CC) $(VENDOR_CFLAGS) -c $$f -o $(B)/v/$$(basename $$f .c).o || exit 1; done
	$(CC) $(CFLAGS) $(CORE_SRC) $(BOARD_SRC) $(B)/v/*.o $(STARTUP) $(LDFLAGS) -o $@
	$(SIZE) $@

$(B)/%.bin: $(B)/%.elf
	$(OBJCOPY) -O binary $< $@
	$(OBJCOPY) -O ihex $< $(B)/$*.hex
	@ls -l $@

test: $(B)/test_core
	./$(B)/test_core

$(B)/test_core: test/test_core.c $(CORE_SRC) src/core/*.h
	@mkdir -p $(B)
	cc -std=c99 -Wall -Wextra -Wno-unused-parameter -g $(SANITIZE) -Isrc/core test/test_core.c $(CORE_SRC) -o $@

clean:
	rm -rf $(B)

.PHONY: all test clean
