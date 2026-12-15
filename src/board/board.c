#include "board.h"

#include <string.h>

#include "bootctl.h"
#include "hal.h"
#include "n32g43x.h"

/* ---------- time ---------- */
static volatile uint32_t s_ms;
void SysTick_Handler(void) { s_ms++; }
uint32_t hal_ms(void) { return s_ms; }

void _init(void) {} /* __libc_init_array wants it (-nostartfiles) */

int board_hse_ok(void) { return (RCC->CFG & RCC_CFG_SCLKSTS) == 0x08; }

uint32_t board_sysclk(void)
{
    RCC_ClocksType c;
    RCC_GetClocksFreqValue(&c);
    return c.SysclkFreq;
}

static void pin(GPIO_Module *g, uint16_t mask, GPIO_ModeType mode, GPIO_PuPdType pull, uint32_t af)
{
    GPIO_InitType gi;
    GPIO_InitStruct(&gi);
    gi.Pin = mask;
    gi.GPIO_Mode = mode;
    gi.GPIO_Pull = pull;
    gi.GPIO_Alternate = af;
    GPIO_InitPeripheral(g, &gi);
}

void board_init(void)
{
    /* SystemInit (startup) switched to the 24 MHz crystal (or stayed on MSI if it failed to start).
     * Everything below derives from the real clock. */
    SystemCoreClockUpdate();
    SysTick_Config(SystemCoreClock / 1000);
    RCC_EnableAPB2PeriphClk(RCC_APB2_PERIPH_AFIO | RCC_APB2_PERIPH_GPIOA | RCC_APB2_PERIPH_GPIOB |
                                RCC_APB2_PERIPH_GPIOC, ENABLE);

    /* Same output levels as the stock firmware (set the level before switching to output). */
    GPIO_SetBits(GPIOA, GPIO_PIN_2 | GPIO_PIN_4 | GPIO_PIN_6);
    GPIO_ResetBits(GPIOB, GPIO_PIN_0 | GPIO_PIN_12);
    GPIO_SetBits(GPIOB, GPIO_PIN_13);
    GPIO_SetBits(GPIOC, GPIO_PIN_13);
    pin(GPIOA, GPIO_PIN_2 | GPIO_PIN_4 | GPIO_PIN_6, GPIO_Mode_Out_PP, GPIO_No_Pull, 0);
    pin(GPIOB, GPIO_PIN_0 | GPIO_PIN_12 | GPIO_PIN_13, GPIO_Mode_Out_PP, GPIO_No_Pull, 0);
    pin(GPIOC, GPIO_PIN_13, GPIO_Mode_Out_PP, GPIO_No_Pull, 0);
}

/* ---------- UART: USART1 PA9/PA10, interrupt-driven rings ---------- */
#define TXQ 512
#define RXQ 256
static volatile uint8_t txq[TXQ], rxq[RXQ];
static volatile uint16_t tx_h, tx_t, rx_h, rx_t;
static volatile uint32_t s_uart_ovf;
static int s_uart_up;

void USART1_IRQHandler(void)
{
    if (USART_GetFlagStatus(USART1, USART_FLAG_RXDNE) != RESET || USART_GetFlagStatus(USART1, USART_FLAG_OREF) != RESET) {
        uint8_t b = (uint8_t)USART_ReceiveData(USART1); /* reading DAT also clears ORE */
        uint16_t n = (uint16_t)((rx_h + 1) % RXQ);
        if (n != rx_t) {
            rxq[rx_h] = b;
            rx_h = n;
        } else {
            s_uart_ovf++;
        }
    }
    if (USART_GetFlagStatus(USART1, USART_FLAG_TXDE) != RESET) {
        if (tx_t != tx_h) {
            USART_SendData(USART1, txq[tx_t]);
            tx_t = (uint16_t)((tx_t + 1) % TXQ);
        } else {
            USART_ConfigInt(USART1, USART_INT_TXDE, DISABLE);
        }
    }
}

void board_uart_init(uint32_t baud)
{
    RCC_EnableAPB2PeriphClk(RCC_APB2_PERIPH_USART1, ENABLE);
    pin(GPIOA, GPIO_PIN_9, GPIO_Mode_AF_PP, GPIO_No_Pull, GPIO_AF4_USART1);
    pin(GPIOA, GPIO_PIN_10, GPIO_Mode_AF_PP, GPIO_Pull_Up, GPIO_AF4_USART1); /* exactly as stock */
    USART_InitType u;
    USART_StructInit(&u);
    u.BaudRate = baud;
    u.WordLength = USART_WL_8B;
    u.StopBits = USART_STPB_1;
    u.Parity = USART_PE_NO;
    u.HardwareFlowControl = USART_HFCTRL_NONE;
    u.Mode = USART_MODE_RX | USART_MODE_TX;
    USART_Init(USART1, &u);
    USART_ConfigInt(USART1, USART_INT_RXDNE, ENABLE);
    NVIC_SetPriority(USART1_IRQn, 1);
    NVIC_EnableIRQ(USART1_IRQn);
    USART_Enable(USART1, ENABLE);
    s_uart_up = 1;
}

void hal_uart_send(const uint8_t *d, uint8_t n)
{
    if (!s_uart_up) return;
    for (uint8_t i = 0; i < n; i++) {
        uint16_t nx = (uint16_t)((tx_h + 1) % TXQ);
        if (nx == tx_t) {
            s_uart_ovf++;
            break;
        }
        txq[tx_h] = d[i];
        tx_h = nx;
    }
    USART_ConfigInt(USART1, USART_INT_TXDE, ENABLE);
}

int board_uart_getc(uint8_t *b)
{
    if (rx_t == rx_h) return 0;
    *b = rxq[rx_t];
    rx_t = (uint16_t)((rx_t + 1) % RXQ);
    return 1;
}

uint32_t board_uart_overflows(void) { return s_uart_ovf; }

/* ---------- CAN: PA11/PA12, polled ---------- */
static int s_can_up;

int board_can_init(const uint16_t *ids)
{
    RCC_EnableAPB1PeriphClk(RCC_APB1_PERIPH_CAN, ENABLE);
    pin(GPIOA, GPIO_PIN_11, GPIO_Mode_Input, GPIO_Pull_Up, GPIO_AF1_CAN); /* as stock */
    pin(GPIOA, GPIO_PIN_12, GPIO_Mode_AF_PP, GPIO_Pull_Up, GPIO_AF1_CAN);
    CAN_DeInit(CAN);

    /* 125 kbit/s: 16 time quanta (1 + 13 + 2), sample point 87.5 %, tq clock 2 MHz.
     * (Stock used 1+13+4 = 18 tq at 18 MHz / 8, sample point 78 %; both work on this bus.) */
    RCC_ClocksType c;
    RCC_GetClocksFreqValue(&c);
    CAN_InitType ci;
    CAN_InitStruct(&ci);
    ci.TTCM = DISABLE;
    ci.ABOM = ENABLE;  /* recover from bus-off by itself */
    ci.AWKUM = DISABLE;
    ci.NART = DISABLE; /* retransmit until acked */
    ci.RFLM = DISABLE;
    ci.TXFP = ENABLE;  /* send in request order: keeps 290 -> 291 -> 292 -> 28F */
    ci.OperatingMode = CAN_Normal_Mode;
    ci.RSJW = CAN_RSJW_1tq;
    ci.TBS1 = CAN_TBS1_13tq;
    ci.TBS2 = CAN_TBS2_2tq;
    ci.BaudRatePrescaler = (uint16_t)(c.Pclk1Freq / (125000u * 16u));
    s_can_up = CAN_Init(CAN, &ci) == CAN_InitSTS_Success;

    CAN_FilterInitType f;
    f.Filter_Num = 0;
    f.Filter_FIFOAssignment = CAN_FIFO0;
    f.Filter_Act = ENABLE;
    if (ids) { /* list mode, four 16-bit IDs: STDID << 5 (RTR = IDE = 0) */
        f.Filter_Mode = CAN_Filter_IdListMode;
        f.Filter_Scale = CAN_Filter_16bitScale;
        f.Filter_HighId = (uint16_t)(ids[0] << 5);
        f.Filter_LowId = (uint16_t)(ids[1] << 5);
        f.FilterMask_HighId = (uint16_t)(ids[2] << 5);
        f.FilterMask_LowId = (uint16_t)(ids[3] << 5);
    } else {
        f.Filter_Mode = CAN_Filter_IdMaskMode;
        f.Filter_Scale = CAN_Filter_32bitScale;
        f.Filter_HighId = f.Filter_LowId = f.FilterMask_HighId = f.FilterMask_LowId = 0;
    }
    CAN_InitFilter(&f);
    return s_can_up;
}

int hal_can_send(uint16_t id, const uint8_t *d, uint8_t len)
{
    if (!s_can_up) return 0;
    CanTxMessage m;
    m.StdId = id;
    m.ExtId = 0;
    m.IDE = CAN_Standard_Id;
    m.RTR = CAN_RTRQ_Data;
    m.DLC = len;
    for (uint8_t i = 0; i < len && i < 8; i++) m.Data[i] = d[i];
    return CAN_TransmitMessage(CAN, &m) != CAN_TxSTS_NoMailBox;
}

int board_can_recv(uint16_t *id, uint8_t *d, uint8_t *len)
{
    if (!s_can_up || CAN_PendingMessage(CAN, CAN_FIFO0) == 0) return 0;
    CanRxMessage m;
    CAN_ReceiveMessage(CAN, CAN_FIFO0, &m);
    if (m.IDE != CAN_Standard_Id || m.RTR != CAN_RTRQ_Data) return 0;
    *id = (uint16_t)m.StdId;
    *len = m.DLC > 8 ? 8 : m.DLC;
    for (uint8_t i = 0; i < *len; i++) d[i] = m.Data[i];
    return 1;
}

/* ---------- ADC: two ladder inputs, PA3 = channel 4 (the car's green SWC wire, verified in the
 * car 2026-12-13) and PB1 = channel 10 (second ladder input, unused here, idles ~3.28 V). Stock
 * reads both every loop (found in the stock app at 0x080037b4). We return the lower of the two,
 * so whichever input has a button pressed wins. ---------- */
void board_adc_init(void)
{
    pin(GPIOB, GPIO_PIN_1, GPIO_Mode_Analog, GPIO_No_Pull, 0);
    pin(GPIOA, GPIO_PIN_3, GPIO_Mode_Analog, GPIO_No_Pull, 0);
    RCC_EnableAHBPeriphClk(RCC_AHB_PERIPH_ADC, ENABLE);
    ADC_ConfigClk(ADC_CTRL3_CKMOD_AHB, RCC_ADCHCLK_DIV4);                /* 24 MHz / 4 = 6 MHz */
    RCC_ConfigAdc1mClk(RCC_ADC1MCLK_SRC_HSE, RCC_ADC1MCLK_DIV24);       /* 1 MHz ADC timebase */
    ADC_InitType ai;
    ADC_InitStruct(&ai);
    ai.MultiChEn = DISABLE;
    ai.ContinueConvEn = DISABLE;
    ai.ExtTrigSelect = ADC_EXT_TRIGCONV_NONE;
    ai.DatAlign = ADC_DAT_ALIGN_R;
    ai.ChsNumber = 1;
    ADC_Init(ADC, &ai);
    ADC_Enable(ADC, ENABLE);
    uint32_t t0 = s_ms;
    while (ADC_GetFlagStatusNew(ADC, ADC_FLAG_RDY) == RESET && s_ms - t0 < 10) {}
    ADC_StartCalibration(ADC);
    t0 = s_ms;
    while (ADC_GetCalibrationStatus(ADC) && s_ms - t0 < 10) {}
    ADC_ConfigRegularChannel(ADC, ADC_CH_10_PB1, 1, ADC_SAMP_TIME_55CYCLES5);
}

static uint16_t adc_read_ch(uint8_t ch)
{
    ADC_ConfigRegularChannel(ADC, ch, 1, ADC_SAMP_TIME_55CYCLES5);
    ADC_EnableSoftwareStartConv(ADC, ENABLE);
    uint32_t guard = 0;
    while (ADC_GetFlagStatus(ADC, ADC_FLAG_ENDC) == RESET && ++guard < 20000) {}
    ADC_ClearFlag(ADC, ADC_FLAG_ENDC);
    ADC_ClearFlag(ADC, ADC_FLAG_STR);
    return ADC_GetDat(ADC);
}

uint16_t board_adc_read(void)
{
    uint16_t a = adc_read_ch(ADC_CH_4_PA3), b = adc_read_ch(ADC_CH_10_PB1);
    return a < b ? a : b;
}

/* ---------- settings: one 2 KB page at the end of the first 64 KB (safe on 64 KB parts too).
 * The linker keeps code below it; flash.sh only erases the pages an image covers, so a firmware
 * update keeps the settings. Erase/program need the HSI running (see tools/n32g43x.tcl). ---------- */
#define SETTINGS_ADDR SETTINGS_PAGE

void hal_settings_load(void *buf, uint16_t n) { memcpy(buf, (const void *)SETTINGS_ADDR, n); }

void hal_settings_save(const void *buf, uint16_t n)
{
    const uint32_t *w = (const uint32_t *)buf;
    RCC_EnableHsi(ENABLE);
    if (RCC_WaitHsiStable() != SUCCESS) return;
    IWDG_ReloadKey();
    FLASH_Unlock();
    FLASH_ClearFlag(FLASH_STS_CLRFLAG);
    if (FLASH_EraseOnePage(SETTINGS_ADDR) == FLASH_COMPL) {
        for (uint16_t i = 0; i < n / 4; i++)
            if (FLASH_ProgramWord(SETTINGS_ADDR + 4u * i, w[i]) != FLASH_COMPL) break;
    }
    FLASH_Lock();
    RCC_EnableHsi(DISABLE);
    IWDG_ReloadKey();
}

/* ---------- watchdog: ~1 s ---------- */
void board_watchdog_init(void)
{
    IWDG_WriteConfig(IWDG_WRITE_ENABLE);
    IWDG_SetPrescalerDiv(IWDG_PRESCALER_DIV32); /* LSI ~40 kHz / 32 = 1.25 kHz */
    IWDG_CntReload(1250);
    IWDG_ReloadKey();
    IWDG_Enable();
}

void board_watchdog_kick(void) { IWDG_ReloadKey(); }

/* ---------- bootloader handshake (src/boot/bootctl.h) ---------- */
#define SHARED ((volatile boot_shared_t *)BOOT_SHARED_ADDR)

int board_has_bootloader(void) { return SCB->VTOR == APP_BASE; }

void board_boot_confirm(void)
{
    if (!board_has_bootloader()) return;
    SHARED->magic = BOOT_SHARED_MAGIC;
    SHARED->request = 0;
    SHARED->boots = 0;
    SHARED->nboots = ~0u;
}

void hal_enter_bootloader(void)
{
    __disable_irq();
    SHARED->magic = BOOT_SHARED_MAGIC;
    SHARED->request = BOOT_REQ_UPDATE;
    SHARED->boots = 0;
    SHARED->nboots = ~0u;
    NVIC_SystemReset(); /* if the chip ignores it, the watchdog resets it within ~1 s */
}
