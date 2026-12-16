#include "bsp_can.h"

#include "driver/twai.h"

#include "freertos/FreeRTOS.h"
#include <string.h>

#include "can_id.h"

#define BSP_CAN_TX_GPIO    GPIO_NUM_38
#define BSP_CAN_RX_GPIO    GPIO_NUM_39

ProjectError_t BSP_CAN_Init(void)
{
    //通用配置
    twai_general_config_t general_config =
        TWAI_GENERAL_CONFIG_DEFAULT(BSP_CAN_TX_GPIO,
                                    BSP_CAN_RX_GPIO,
                                    TWAI_MODE_NORMAL);
    //位时序配置：500 kbit/s
     twai_timing_config_t timing_config =
        TWAI_TIMING_CONFIG_500KBITS();
    //接收过滤器配置：接收全部报文
    twai_filter_config_t filter_config =
        TWAI_FILTER_CONFIG_ACCEPT_ALL();
    //安装 TWAI 驱动
    esp_err_t ret = twai_driver_install(&general_config,
                                        &timing_config,
                                        &filter_config);
    switch (ret)
    {
        case ESP_OK:
            return PROJECT_OK;

        case ESP_ERR_INVALID_ARG:
            return PROJECT_ERR_INVALID_ARG;

        case ESP_ERR_INVALID_STATE:
        case ESP_ERR_NO_MEM:
        default:
            return PROJECT_ERR_UNAVAILABLE;
    }                                   
}

ProjectError_t BSP_CAN_Start(void)
{
    esp_err_t ret = twai_start();

    if (ret != ESP_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

ProjectError_t BSP_CAN_Stop(void)
{
    esp_err_t ret = twai_stop();

    if (ret != ESP_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

// 发起 CAN 控制器 Bus-Off 恢复
ProjectError_t BSP_CAN_InitiateRecovery(void)
{
    esp_err_t ret = twai_initiate_recovery();

    if (ret != ESP_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

ProjectError_t BSP_CAN_Send(const CanFrame_t *frame,
                            uint32_t timeout_ms)
{   
    twai_message_t message = {0};
    TickType_t timeout_ticks;
    esp_err_t ret;

    //检查输入参数
    if (frame == NULL ||
        frame->id > CAN_STD_ID_MAX ||
        frame->len > CAN_FRAME_MAX_DATA_LEN)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    //配置 CAN 报文属性
    message.identifier = frame->id; 
    message.extd = 0;    // 标准帧
    message.rtr = 0;     // 数据帧
    message.ss = 0;      // 允许自动重发
    message.self = 0;    // 不请求自接收
    message.dlc_non_comp = 0;

    //设置数据长度并复制载荷
    message.data_length_code = frame->len;
    memcpy(message.data, frame->data, frame->len);
    //将毫秒转换为 FreeRTOS 系统节拍
    timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    //提交发送请求
    ret = twai_transmit(&message, timeout_ticks);
    switch (ret)
    {
        case ESP_OK:
            return PROJECT_OK;

        case ESP_ERR_INVALID_ARG:
            return PROJECT_ERR_INVALID_ARG;

        case ESP_ERR_TIMEOUT:
            return (timeout_ms == 0U)
                       ? PROJECT_ERR_BUSY
                       : PROJECT_ERR_TIMEOUT;

        case ESP_FAIL:
            return PROJECT_ERR_BUSY;

        case ESP_ERR_INVALID_STATE:
        case ESP_ERR_NOT_SUPPORTED:
        default:
            return PROJECT_ERR_UNAVAILABLE;
    }
}

ProjectError_t BSP_CAN_Receive(CanFrame_t *out_frame,
                               uint32_t timeout_ms)
{
    twai_message_t message = {0};
    twai_status_info_t status = {0};
    CanFrame_t frame = {0};

    TickType_t timeout_ticks;
    esp_err_t ret;

    if (out_frame == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    //检查控制器运行状态
    ret = twai_get_status_info(&status);
    if (ret != ESP_OK ||
        status.state != TWAI_STATE_RUNNING)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    //将毫秒转换为 FreeRTOS 系统节拍
    timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    //从 TWAI 接收队列中读取一帧报文
    ret = twai_receive(&message, timeout_ticks);

    switch (ret)
    {
        case ESP_OK:
            break;

        case ESP_ERR_TIMEOUT:
            return (timeout_ms == 0U)
                       ? PROJECT_ERR_NO_DATA
                       : PROJECT_ERR_TIMEOUT;

        case ESP_ERR_INVALID_ARG:
            return PROJECT_ERR_INVALID_ARG;

        case ESP_ERR_INVALID_STATE:
        default:
            return PROJECT_ERR_UNAVAILABLE;
    }
    //检查接收报文的合法性
    if (message.extd != 0U ||
        message.rtr != 0U ||
        message.identifier > CAN_STD_ID_MAX ||
        message.data_length_code > CAN_FRAME_MAX_DATA_LEN)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    frame.id = message.identifier;
    frame.len = message.data_length_code;

    memcpy(frame.data, message.data, frame.len);
    *out_frame = frame;

    return PROJECT_OK;
}                               

ProjectError_t BSP_CAN_GetState(BspCanState_t *out_state)
{
    twai_status_info_t status = {0};
    BspCanState_t state;
    esp_err_t ret;

    if (out_state == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

     ret = twai_get_status_info(&status);

     if (ret != ESP_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    switch (status.state)
    {
        case TWAI_STATE_STOPPED:
            state = BSP_CAN_STATE_STOPPED;
            break;

        case TWAI_STATE_RUNNING:
            state = BSP_CAN_STATE_RUNNING;
            break;

        case TWAI_STATE_BUS_OFF:
            state = BSP_CAN_STATE_BUS_OFF;
            break;

        case TWAI_STATE_RECOVERING:
            state = BSP_CAN_STATE_RECOVERING;
            break;

        default:
            return PROJECT_ERR_UNAVAILABLE;
    }

    *out_state = state;

    return PROJECT_OK;
}

ProjectError_t BSP_CAN_GetError(BspCanErrorInfo_t *out_error)
{
    twai_status_info_t status = {0};
    BspCanErrorInfo_t error_info = {0};
    esp_err_t ret;

    if (out_error == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    ret = twai_get_status_info(&status);

    if (ret != ESP_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    error_info.tx_error_counter = status.tx_error_counter;
    error_info.rx_error_counter = status.rx_error_counter;

    error_info.tx_failed_count  = status.tx_failed_count;
    error_info.rx_missed_count  = status.rx_missed_count;
    error_info.rx_overrun_count = status.rx_overrun_count;
    error_info.bus_error_count  = status.bus_error_count;

    *out_error = error_info;

    return PROJECT_OK;
}