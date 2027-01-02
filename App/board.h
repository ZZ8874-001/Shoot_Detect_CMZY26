#ifndef APP_BOARD_H
#define APP_BOARD_H

#include "main.h"
#include <stdbool.h>
#include <stdint.h>

/* 手写代码只从此处引用 CubeMX 句柄；物理输出编号以原理图为准。 */
extern ADC_HandleTypeDef hadc1;
extern DMA_HandleTypeDef hdma_adc1;
extern CAN_HandleTypeDef hcan1;
extern COMP_HandleTypeDef hcomp2;
extern DAC_HandleTypeDef hdac1;
extern OPAMP_HandleTypeDef hopamp1;
extern TIM_HandleTypeDef htim1;
extern TIM_HandleTypeDef htim2;
extern TIM_HandleTypeDef htim15;
extern TIM_HandleTypeDef htim16;
extern DMA_HandleTypeDef hdma_tim1_ch1;
extern DMA_HandleTypeDef hdma_tim1_ch2;
void Board_ClearAdcPending(void);
bool Board_AdcDmaArmed(const volatile uint16_t *buffer,uint32_t points);

#define BOARD_CORE_HZ             80000000UL
#define BOARD_SAMPLE_HZ           100000UL
#define BOARD_TICK_US             10UL
#define BOARD_CYCLES_PER_US       (BOARD_CORE_HZ / 1000000UL)
#define BOARD_SAMPLE_PER_MS       (BOARD_SAMPLE_HZ / 1000UL)
#define BOARD_ADC_RING_SIZE       8192UL
#define BOARD_ADC_SLICE_SIZE      64UL
#define BOARD_ADC_READ_GUARD      32UL
#define BOARD_PULSE_DEPTH         8U
#define BOARD_PULSE_CHANNELS      2UL
#define BOARD_PULSE_WIDTH_TICKS   5UL
#define BOARD_PULSE_LEAD_TICKS    3UL
#define BOARD_PULSE_MAX_FUTURE    5000UL
#define BOARD_CAN_QUEUE_SIZE      16U
#define BOARD_CAN_COMMAND_ID      0x520U
#define BOARD_CAN_STD_ID_MAX      0x7FFUL
#define BOARD_CAN_MAX_DLC         8UL
#define BOARD_CAN_TX_MAILBOXES    3UL
#define BOARD_CAN_MAILBOX_BIT_STRIDE 8UL   /* TSR 等寄存器中相邻邮箱的位间隔 */
#define BOARD_CAN_FILTER_ID_SHIFT 5UL      /* HAL 过滤器：标准 ID 左移 5 位对齐到 bit31:21 */
#define BOARD_CAN_FILTER_IDE_RTR_MASK 6UL  /* IDE=0、RTR=0，只接收标准数据帧 */
#define BOARD_CAN_FILTER_SLAVE_BANK 14UL   /* 单 CAN 实例：14 个过滤器组之后的从机起始组 */
#define BOARD_CAN_RX_ISR_BATCH    3UL      /* RX0 中断一次最多搬出的帧数 */
#define BOARD_CAN_DEBUG_DLC       4UL      /* 命令12 调试测试帧固定 DLC */
#define BOARD_CAN_PRESCALER       5UL      /* 1 Mbit/s: 80MHz/5/(1+12+3) */
#define BOARD_CAN_TX_TIMEOUT_MS   100UL
#define BOARD_CAN_START_TIMEOUT_MS 1000UL
#define BOARD_POWER_TIMEOUT_MS     2000UL
#define BOARD_POWER_ENABLE_MS      1UL     /* PVD 使能后的工程裕量 */
#define BOARD_POWER_MIN_QUALIFY_MS 2UL     /* 最低门连续合格时间 */
#define BOARD_CLOCK_TIMEOUT_MS     1000UL
#define BOARD_CLOCK_PROBE_MS       10UL
#define BOARD_CLOCK_PROBE_WINDOWS  2UL     /* 连续两个窗口合格才算时钟合格 */
#define BOARD_RATE_MIN_PERCENT     90UL    /* 采样率粗检/时钟探测下限: 100 kS/s -10% */
#define BOARD_RATE_MAX_PERCENT     110UL   /* 上限 +10% */
#define BOARD_RATE_PERCENT_BASE    100UL
#define BOARD_BOOT_SAMPLE_MS       20UL
#define BOARD_ANALOG_SETTLE_US     100UL
#define BOARD_ADC_TIMEOUT_MS      10UL
#define BOARD_CLOCK_STALL_MS      2UL
#define BOARD_ADC_POLL_BUDGET_US   250UL
#define BOARD_ADC_POLL_TIMEOUT_MS  81UL    /* 快照间隔看门狗: 8192 点环约 81.92 ms */
#define BOARD_ADC_DIAG_POINTS      32UL
#define BOARD_ADC_STATS_POINTS     256UL   /* 累计至少 256 点后才发布噪声/均值统计 */
#define BOARD_ADC_BOOSTER_SETTLE_US 300U   /* 电源未合格时启用 SYSCFG booster 的等待 */
#define BOARD_ADC_CONV_GAP_MS      2UL     /* 低速诊断两次转换组间隔超过 2 ms 丢弃首组 */
#define BOARD_ADC_CONV_GAP_CYCLES  (BOARD_CORE_HZ / 1000UL)
#define BOARD_ADC_DIAG_GUARD_US    20UL    /* 诊断每路切换后等待 */
#define BOARD_ADC_MAX_CODE         4095UL  /* 12 位满量程码 */
#define BOARD_ADC_FULL_SPAN        8190UL  /* 2 × 4095，两路单端和的满量程 */
#define BOARD_ADC_HALF_SPAN        2048UL  /* 差分偏移二进制中零差分的左/右半摆幅 */
#define BOARD_ADC_RESOLUTION_BITS  12UL
#define BOARD_ADC_OVERSAMPLING_RATIO 4UL
#define BOARD_ADC_OVERSAMPLING_SHIFT 2UL
#define BOARD_ADC_SAMPLE_CYCLES_X10 125UL  /* 12.5 周期采样时间 ×10 */
#define BOARD_VREFINT_CAL_MV       3000UL  /* VREFINT 工厂校准条件 */
#define BOARD_UV_PER_MV            1000UL
#define BOARD_DAC_INIT_CODE        2048UL  /* 上电门限：DAC 中点 */
#define BOARD_DAC_MAX_CODE         4095UL
#define BOARD_DAC_SETTLE_MS        2UL     /* 阈值/比较器/比较器启动后的建立期限 */
#define BOARD_LED_CONFIRM_MS       200UL   /* PB1 确认事件点亮时间 */
#define BOARD_LED_FAULT_BLINK_MS   100UL
#define BOARD_LED_IDLE_BLINK_MS    500UL
#define BOARD_EMITTER_PERIOD_MIN_US 2UL
#define BOARD_EMITTER_PERIOD_MAX_US 65536UL
#define BOARD_EMITTER_CONTINUOUS_PERIOD_US 1000UL /* 两阶段标定之间启用100%占空比，周期不产生调制边沿。 */
#define BOARD_TIM16_PRESCALER      79UL    /* TIM16 1 us 分辨率（80 MHz / 80） */
#define BOARD_TIM2_ARR             99UL    /* 20 MHz ETR /2, ARR=99 → 100 kHz 触发 */
#define BOARD_TIM2_CCR2            50UL    /* CH2 50% 占空比 */
#define BOARD_FLASH_MIN_KB         128UL
/* CH5差分正端PA0=源端参考，负端PA1=TIA；DMA保留零差分为2048的原始编码。 */
#define BOARD_ADC_STREAM_CHANNEL   ADC_CHANNEL_5
#define BOARD_ADC_STREAM_NUMBER    5UL
#define BOARD_ADC_ZERO_CODE        2048UL
/* 首轮生产台架命名工程配置（源自研究分支 startup static 实测调整，不是硬件规格精度）。
 * 低速开机检查通过不代表过球动态共模合格；见 Docs/Photogate_DSP_40_Development_Plan.md。 */
#define BOARD_ENG_PROFILE_GATE_SHADOW 1
#define BOARD_ADC_COMMON_MODE_MV   150UL

/* 本板VDDA/VREF+由VDD的3.3V经L9供给，不是可独立断电的电源域。
 * 独立模拟电源变体才需把PVM4作为ADC粗测前置门。 */
#ifndef BOARD_VDDA_INDEPENDENT
#define BOARD_VDDA_INDEPENDENT 0
#endif
#if (BOARD_VDDA_INDEPENDENT != 0) && (BOARD_VDDA_INDEPENDENT != 1)
#error "BOARD_VDDA_INDEPENDENT must be 0 or 1"
#endif

typedef enum {
    BOARD_OK = 0,
    BOARD_BUSY,
    BOARD_INVALID,
    BOARD_NOT_READY,
    BOARD_EXPIRED,
    BOARD_FULL,
    BOARD_CONFLICT,
    BOARD_ERROR
} board_result_t;

enum {
    BOARD_CONFIG_CLOCK = 1UL << 0,
    BOARD_CONFIG_ADC = 1UL << 1,
    BOARD_CONFIG_ADC_DMA = 1UL << 2,
    BOARD_CONFIG_TIM2 = 1UL << 3,
    BOARD_CONFIG_CASCADE = 1UL << 4,
    BOARD_CONFIG_PULSE_DMA = 1UL << 5,
    BOARD_CONFIG_CAN = 1UL << 6,
    BOARD_CONFIG_FLASH = 1UL << 7,
    BOARD_CONFIG_PWM = 1UL << 8
};

#define BOARD_CONFIG_ADC_CORE (BOARD_CONFIG_CLOCK | BOARD_CONFIG_FLASH | BOARD_CONFIG_ADC)
#define BOARD_CONFIG_ACQUISITION (BOARD_CONFIG_ADC_CORE | BOARD_CONFIG_ADC | BOARD_CONFIG_ADC_DMA | \
                                  BOARD_CONFIG_TIM2 | BOARD_CONFIG_CASCADE)

typedef enum {
    BOARD_BOOT_RESET = 1, BOARD_BOOT_HAL, BOARD_BOOT_CLOCK, BOARD_BOOT_GPIO,
    BOARD_BOOT_DMA, BOARD_BOOT_OPAMP, BOARD_BOOT_ADC, BOARD_BOOT_CAN,
    BOARD_BOOT_TIM1, BOARD_BOOT_TIM2, BOARD_BOOT_COMP, BOARD_BOOT_DAC,
    BOARD_BOOT_LPTIM, BOARD_BOOT_TIM15, BOARD_BOOT_TIM16, BOARD_BOOT_APP
} board_boot_stage_t;

typedef struct {
    uint32_t early_valid, reset_csr;
    uint32_t stage, completed_mask, failed_mask, failure_stage, failures;
} board_boot_metrics_t;
extern volatile board_boot_metrics_t s_board;

uint32_t Board_CheckConfiguration(void);
void Board_InitRuntime(void);
void Board_EmergencyOutputsLow(void);
void Board_EarlyInit(void);
void Board_BootMark(board_boot_stage_t stage);
void Board_BootComplete(board_boot_stage_t stage);
bool Board_HandleInitFailure(void);
void Board_EmitterPinLow(void);
void Board_EmitterPinAlternate(void);
void Board_PulsePinsLow(void);
void Board_PulsePinsAlternate(void);
uint32_t Board_VrefintCalibration(void);
void Board_ResetAdc(void);

static inline uint32_t Board_IrqSave(void)
{
    uint32_t saved = __get_PRIMASK();
    __disable_irq();
    __DMB();
    return saved;
}

static inline void Board_IrqRestore(uint32_t saved)
{
    __DMB();
    __set_PRIMASK(saved);
}

static inline bool Board_DeadlineReached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

#endif
