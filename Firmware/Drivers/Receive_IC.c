#include "main.h"
#include "Receive_IC.h"
#include <string.h>

TIM_HandleTypeDef htim2;

/* 只有收到下一次同步间隔，才能确定上一帧没有缺路或多路。 */
static struct {
    uint32_t last_edge_us;
    uint32_t last_edge_ms;
    uint32_t frame_start_us;
    uint16_t pending[RC_CHANNEL_COUNT];
    uint8_t have_edge;
    uint8_t synced;
    uint8_t count;
    uint8_t candidate_count;
    uint8_t expected_count;
} s_ppm;

/* 中断发布整帧。控制任务只通过 IC_GetSnapshot 读取。 */
volatile uint16_t PWM_IN_Wid[RC_CHANNEL_COUNT];
static volatile uint32_t s_frame_ms;
static volatile uint8_t s_valid_mask;

void IC_Init(void)
{
    GPIO_InitTypeDef gpio = {0};
    TIM_IC_InitTypeDef capture = {0};
    uint8_t i;

    memset(&s_ppm, 0, sizeof(s_ppm));
    s_ppm.expected_count = RC_PPM_CHANNELS;
    for (i = 0u; i < RC_CHANNEL_COUNT; ++i) PWM_IN_Wid[i] = 0u;
    s_frame_ms = 0u;
    s_valid_mask = 0u;

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_TIM2_CLK_ENABLE();
    gpio.Pin = PPM_INPUT_PIN;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    gpio.Pull = GPIO_PULLUP;
    gpio.Alternate = GPIO_AF1_TIM2;
    HAL_GPIO_Init(PPM_INPUT_PORT, &gpio);

    htim2.Instance = TIM2;
    htim2.Init.Prescaler = 84u - 1u; /* TIM2 时钟 84 MHz，计数单位 1 µs。 */
    htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
    htim2.Init.Period = 0xFFFFFFFFu;
    if (HAL_TIM_Base_Init(&htim2) != HAL_OK || HAL_TIM_IC_Init(&htim2) != HAL_OK) {
        Error_Handler();
        return;
    }

    capture.ICFilter = 0x04u;
    capture.ICPolarity = TIM_ICPOLARITY_RISING;
    capture.ICPrescaler = TIM_ICPSC_DIV1;
    capture.ICSelection = TIM_ICSELECTION_DIRECTTI;
    if (HAL_TIM_IC_ConfigChannel(&htim2, &capture, TIM_CHANNEL_1) != HAL_OK) {
        Error_Handler();
        return;
    }

    HAL_NVIC_SetPriority(TIM2_IRQn, 2u, 0u);
    HAL_NVIC_EnableIRQ(TIM2_IRQn);
    if (HAL_TIM_IC_Start_IT(&htim2, TIM_CHANNEL_1) != HAL_OK) {
        Error_Handler();
    }
}

void IC_GetSnapshot(RC_Input_t *input)
{
    uint32_t primask;
    uint8_t i;
    if (input == 0) return;
    primask = __get_PRIMASK();
    __disable_irq();
    for (i = 0u; i < RC_CHANNEL_COUNT; ++i) {
        input->pulse_us[i] = PWM_IN_Wid[i];
        input->updated_ms[i] = s_frame_ms;
    }
    input->valid_mask = s_valid_mask;
    __set_PRIMASK(primask);
    if ((uint32_t)(HAL_GetTick() - input->updated_ms[0]) >= RC_SIGNAL_TIMEOUT_MS) {
        input->valid_mask = 0u;
    }
}

/* 丢弃本帧余下的间隔，下一次同步之前不再给通道编号。 */
static void PPM_RejectFrame(void)
{
    s_valid_mask = 0u;
    s_ppm.synced = 0u;
    s_ppm.candidate_count = 0u;
}

static void PPM_EndFrame(uint32_t now_ms)
{
    uint8_t i;
    if (s_ppm.count < RC_CHANNEL_COUNT) {
        PPM_RejectFrame();
        return;
    }
    if (s_ppm.expected_count == 0u) {
        /* 自动识别时，连续两帧路数一致才锁定，避免启动时收到半帧。 */
        if (s_ppm.candidate_count != s_ppm.count) {
            s_ppm.candidate_count = s_ppm.count;
            return;
        }
        s_ppm.expected_count = s_ppm.count;
    }
    if (s_ppm.count != s_ppm.expected_count) {
        PPM_RejectFrame();
        return;
    }
    for (i = 0u; i < RC_CHANNEL_COUNT; ++i) PWM_IN_Wid[i] = s_ppm.pending[i];
    s_frame_ms = now_ms;
    s_valid_mask = RC_ALL_CHANNELS_MASK;
}

void HAL_TIM_IC_CaptureCallback(TIM_HandleTypeDef *htim)
{
    uint32_t edge_us, now_ms, interval_us;
    if (htim->Instance != TIM2 || htim->Channel != HAL_TIM_ACTIVE_CHANNEL_1) return;

    edge_us = HAL_TIM_ReadCapturedValue(htim, TIM_CHANNEL_1);
    if (__HAL_TIM_GET_FLAG(htim, TIM_FLAG_CC1OF) != RESET) {
        __HAL_TIM_CLEAR_FLAG(htim, TIM_FLAG_CC1OF);
        PPM_RejectFrame();
        s_ppm.have_edge = 0u;
        return;
    }

    now_ms = HAL_GetTick();
    /* 相邻上升沿作无符号减法，可跨 TIM2 回绕。长时间断线后必须重新同步。 */
    interval_us = edge_us - s_ppm.last_edge_us;
    if ((uint32_t)(now_ms - s_ppm.last_edge_ms) >= RC_SIGNAL_TIMEOUT_MS) {
        s_ppm.have_edge = 0u;
        s_ppm.expected_count = RC_PPM_CHANNELS;
    }
    s_ppm.last_edge_us = edge_us;
    s_ppm.last_edge_ms = now_ms;
    if (!s_ppm.have_edge || interval_us > RC_PPM_FRAME_MAX_US) {
        PPM_RejectFrame();
        s_ppm.have_edge = 1u;
        return;
    }

    if (s_ppm.synced && (uint32_t)(edge_us - s_ppm.frame_start_us) > RC_PPM_FRAME_MAX_US) {
        PPM_RejectFrame();
    }
    if (interval_us >= RC_PPM_SYNC_MIN_US) {
        if (s_ppm.synced) PPM_EndFrame(now_ms);
        s_ppm.frame_start_us = edge_us;
        s_ppm.count = 0u;
        s_ppm.synced = 1u;
        return;
    }
    if (!s_ppm.synced) return;

    /* 辅助通道也要校验，避免丢边沿后把错位数据当成油门。 */
    if (interval_us < RC_VALID_MIN_US || interval_us > RC_VALID_MAX_US ||
        s_ppm.count >= RC_PPM_MAX_CHANNELS ||
        (s_ppm.expected_count != 0u && s_ppm.count >= s_ppm.expected_count)) {
        PPM_RejectFrame();
        return;
    }
    if (s_ppm.count < RC_CHANNEL_COUNT) {
        s_ppm.pending[s_ppm.count] = (uint16_t)interval_us;
    }
    ++s_ppm.count;
}
