#include "stm32f10x.h"
#include "HC_SR04.h"

#define TRIG_PIN          GPIO_Pin_12
#define ECHO_PIN          GPIO_Pin_11
#define ECHO_LINE         EXTI_Line11
#define PERIOD_MS         100U
#define TIMEOUT_MS        30U
#define TRIG_US           20U
#define US_PER_CM         58U
#define MIN_US            (2U * US_PER_CM)
#define MAX_US            (400U * US_PER_CM)

/* 本工程的 core_cm3.h 未声明 DWT。仅启用并读取内核周期计数器，不复位它。 */
#ifndef DWT
#define CYCLE_CTRL        (*(__IO uint32_t *)0xE0001000UL)
#define CYCLE_COUNT       (*(__IO uint32_t *)0xE0001004UL)
#else
#define CYCLE_CTRL        DWT->CTRL
#define CYCLE_COUNT       DWT->CYCCNT
#endif

typedef enum { IDLE, TRIGGER, WAIT_RISE, WAIT_FALL } EchoState;

static volatile EchoState state;
static volatile uint32_t pulseCycles;    /* 一次写入发布一个结果，0 表示无效 */
static uint32_t riseCycles;
static uint32_t cyclesPerUs;
static uint8_t phaseMs;

void HC_SR04_Init(void)
{
    GPIO_InitTypeDef gpio;
    EXTI_InitTypeDef exti;
    NVIC_InitTypeDef irq;
    TIM_OCInitTypeDef oc;

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_AFIO |
                           RCC_APB2Periph_TIM1, ENABLE);
    GPIO_ResetBits(GPIOA, TRIG_PIN);
    gpio.GPIO_Speed = GPIO_Speed_2MHz;
    gpio.GPIO_Pin = TRIG_PIN;
    gpio.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_Init(GPIOA, &gpio);
    gpio.GPIO_Pin = ECHO_PIN;
    gpio.GPIO_Mode = GPIO_Mode_IPD;
    GPIO_Init(GPIOA, &gpio);

    state = IDLE;
    phaseMs = 0;
    pulseCycles = 0;
    cyclesPerUs = SystemCoreClock / 1000000U;
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    CYCLE_CTRL |= 1U;

    /* 仅用 CC1 内部比较中断，不使能通道输出，PA8 仍由无线模块使用。 */
    TIM_OCStructInit(&oc);
    oc.TIM_OCMode = TIM_OCMode_Timing;
    oc.TIM_OutputState = TIM_OutputState_Disable;
    TIM_OC1Init(TIM1, &oc);
    TIM_ITConfig(TIM1, TIM_IT_CC1, DISABLE);
    TIM_ClearITPendingBit(TIM1, TIM_IT_CC1);

    GPIO_EXTILineConfig(GPIO_PortSourceGPIOA, GPIO_PinSource11);
    exti.EXTI_Line = ECHO_LINE;
    exti.EXTI_Mode = EXTI_Mode_Interrupt;
    exti.EXTI_Trigger = EXTI_Trigger_Rising_Falling;
    exti.EXTI_LineCmd = ENABLE;
    EXTI_Init(&exti);
    EXTI->IMR &= ~ECHO_LINE;
    EXTI_ClearITPendingBit(ECHO_LINE);

    /* 工程统一使用优先级分组 2。边沿处理可抢占 TIM1 更新与串口中断。 */
    irq.NVIC_IRQChannelPreemptionPriority = 0;
    irq.NVIC_IRQChannelSubPriority = 0;
    irq.NVIC_IRQChannelCmd = ENABLE;
    irq.NVIC_IRQChannel = TIM1_CC_IRQn;
    NVIC_Init(&irq);
    irq.NVIC_IRQChannel = EXTI15_10_IRQn;
    NVIC_Init(&irq);
}

/* TIM1 以 1 MHz 向上计数，ARR=999。每轮在第 5 ms 触发，错开控制计算。 */
void HC_SR04_Tick1ms(void)
{
    uint16_t compare;
    uint32_t mask;

    if (++phaseMs == PERIOD_MS)
    {
        phaseMs = 0;
    }
    if (phaseMs == 5U + TIMEOUT_MS && state != IDLE)
    {
        EXTI->IMR &= ~ECHO_LINE;
        TIM_ITConfig(TIM1, TIM_IT_CC1, DISABLE);
        GPIO_ResetBits(GPIOA, TRIG_PIN);
        state = IDLE;
        pulseCycles = 0;
    }
    if (phaseMs != 5U)
    {
        return;
    }

    if (GPIO_ReadInputDataBit(GPIOA, ECHO_PIN) != Bit_RESET)
    {
        pulseCycles = 0;                /* 触发前 ECHO 已高，跳过本轮 */
        return;
    }

    /* 避免串口中断恰好落在设置比较值与清旧标志之间，错过本次比较。 */
    mask = __get_PRIMASK();
    __disable_irq();
    state = TRIGGER;
    GPIO_SetBits(GPIOA, TRIG_PIN);
    compare = (uint16_t)((TIM_GetCounter(TIM1) + TRIG_US) % 1000U);
    TIM_SetCompare1(TIM1, compare);
    TIM_ClearITPendingBit(TIM1, TIM_IT_CC1);
    TIM_ITConfig(TIM1, TIM_IT_CC1, ENABLE);
    __set_PRIMASK(mask);
}

void TIM1_CC_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM1, TIM_IT_CC1) != RESET)
    {
        GPIO_ResetBits(GPIOA, TRIG_PIN);
        TIM_ITConfig(TIM1, TIM_IT_CC1, DISABLE);
        TIM_ClearITPendingBit(TIM1, TIM_IT_CC1);
        EXTI_ClearITPendingBit(ECHO_LINE);
        state = WAIT_RISE;
        EXTI->IMR |= ECHO_LINE;
    }
}

void EXTI15_10_IRQHandler(void)
{
    uint32_t now = CYCLE_COUNT;
    if (EXTI_GetITStatus(ECHO_LINE) == RESET)
    {
        return;
    }
    EXTI_ClearITPendingBit(ECHO_LINE);
    if (GPIO_ReadInputDataBit(GPIOA, ECHO_PIN) != Bit_RESET)
    {
        if (state == WAIT_RISE)
        {
            riseCycles = now;
            state = WAIT_FALL;
        }
    }
    else if (state == WAIT_FALL)
    {
        EXTI->IMR &= ~ECHO_LINE;
        pulseCycles = now - riseCycles;  /* 无符号差值允许计数器跨零 */
        state = IDLE;
    }
}

float HC_SR04_GetDistance(void)
{
    uint32_t width = pulseCycles;
    if (width == 0U || width < MIN_US * cyclesPerUs || width > MAX_US * cyclesPerUs)
    {
        return -1.0f;
    }
    return (float)width / (float)(cyclesPerUs * US_PER_CM);
}
