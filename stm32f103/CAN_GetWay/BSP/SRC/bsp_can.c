#include "bsp_can.h"

#include "can_id.h"
#include "error_code.h"
#include "main.h"
#include "FreeRTOS.h"
#include "task.h"

extern CAN_HandleTypeDef hcan;

static volatile uint32_t tx_complete_count;
static volatile uint32_t last_irq_error;

static const uint32_t can_notifications =
    CAN_IT_TX_MAILBOX_EMPTY     |
    CAN_IT_RX_FIFO0_MSG_PENDING |
    CAN_IT_RX_FIFO0_OVERRUN     |
    CAN_IT_ERROR_WARNING        |
    CAN_IT_ERROR_PASSIVE        |
    CAN_IT_BUSOFF               |
    CAN_IT_LAST_ERROR_CODE      |
    CAN_IT_ERROR;

static uint16_t filter_std_data_id(CanId_t id)
{
    return (uint16_t)(id << 5U);
}

ProjectError_t BSP_CAN_Init(void)
{
    CAN_FilterTypeDef filter = {0};

    if (HAL_CAN_GetState(&hcan) != HAL_CAN_STATE_READY)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    filter.FilterBank = 0U;
    filter.FilterMode = CAN_FILTERMODE_IDLIST;
    filter.FilterScale = CAN_FILTERSCALE_16BIT;
    filter.FilterFIFOAssignment = CAN_FILTER_FIFO0;
    filter.FilterActivation = ENABLE;

    filter.FilterIdHigh     = filter_std_data_id(CAN_ID_CONFIG_REQUEST);
    filter.FilterIdLow      = filter_std_data_id(CAN_ID_CONFIG_RESPONSE);
    filter.FilterMaskIdHigh = filter_std_data_id(CAN_ID_HEARTBEAT);
    filter.FilterMaskIdLow  = filter_std_data_id(CAN_ID_SAMPLE);

    if (HAL_CAN_ConfigFilter(&hcan, &filter) != HAL_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

ProjectError_t BSP_CAN_Start(void)
{
    if (HAL_CAN_Start(&hcan) != HAL_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    if (HAL_CAN_ActivateNotification(&hcan, can_notifications) != HAL_OK)
    {
        (void)HAL_CAN_Stop(&hcan);
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

ProjectError_t BSP_CAN_Stop(void)
{
    if (HAL_CAN_DeactivateNotification(&hcan, can_notifications) != HAL_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    if (HAL_CAN_Stop(&hcan) != HAL_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

uint32_t BSP_CAN_GetFreeMailboxCount(void)
{
    return HAL_CAN_GetTxMailboxesFreeLevel(&hcan);
}

uint32_t BSP_CAN_GetTxCompleteCount(void)
{
    return tx_complete_count;
}

uint32_t BSP_CAN_GetState(void)
{
    return (uint32_t)HAL_CAN_GetState(&hcan);
}

uint32_t BSP_CAN_GetError(void)
{
    return HAL_CAN_GetError(&hcan);
}

uint32_t BSP_CAN_GetLastIrqError(void)
{
    return last_irq_error;
}

ProjectError_t BSP_CAN_Send(const CanFrame_t *frame, uint32_t timeout_ms)
{
    CAN_TxHeaderTypeDef header = {0};
    uint32_t mailbox;
    uint32_t start_ms;

    if (frame == NULL ||
        frame->id > CAN_STD_ID_MAX ||
        frame->len > CAN_FRAME_MAX_DATA_LEN)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    header.StdId = frame->id;
    header.IDE = CAN_ID_STD;
    header.RTR = CAN_RTR_DATA;
    header.DLC = frame->len;
    header.TransmitGlobalTime = DISABLE;

    start_ms = HAL_GetTick();

    for(;;)
    {
        if (HAL_CAN_GetState(&hcan) != HAL_CAN_STATE_LISTENING)
        {
            return PROJECT_ERR_UNAVAILABLE;
        }

        taskENTER_CRITICAL();
        if (HAL_CAN_GetTxMailboxesFreeLevel(&hcan) > 0U)
        {
            HAL_StatusTypeDef status =
                HAL_CAN_AddTxMessage(&hcan, &header, frame->data, &mailbox);
            taskEXIT_CRITICAL();

            return (status == HAL_OK) ? PROJECT_OK : PROJECT_ERR_UNAVAILABLE;
        }
        taskEXIT_CRITICAL();

        if (timeout_ms == 0U)
        {
            return PROJECT_ERR_BUSY;
        }

        if ((HAL_GetTick() - start_ms) >= timeout_ms)
        {
            return PROJECT_ERR_TIMEOUT;
        }

        vTaskDelay(1U);
    }
}

ProjectError_t BSP_CAN_Receive(CanFrame_t *out_frame, uint32_t timeout_ms)
{
    CAN_RxHeaderTypeDef header = {0};
    CanFrame_t frame = {0};
    uint32_t start_ms;

    if (out_frame == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    start_ms = HAL_GetTick();
    for(;;)
    {
        if (HAL_CAN_GetState(&hcan) != HAL_CAN_STATE_LISTENING)
        {
            return PROJECT_ERR_UNAVAILABLE;
        }

        if (HAL_CAN_GetRxFifoFillLevel(&hcan, CAN_RX_FIFO0) > 0U)
        {
            break;
        }

        if (timeout_ms == 0U)
        {
            return PROJECT_ERR_NO_DATA;
        }

        if ((HAL_GetTick() - start_ms) >= timeout_ms)
        {
            return PROJECT_ERR_TIMEOUT;
        }

        vTaskDelay(1U);
    }

    HAL_StatusTypeDef read_status =
        HAL_CAN_GetRxMessage(&hcan, CAN_RX_FIFO0, &header, frame.data);

    HAL_StatusTypeDef notify_status =
        HAL_CAN_ActivateNotification(&hcan, CAN_IT_RX_FIFO0_MSG_PENDING);

    if (read_status != HAL_OK || notify_status != HAL_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    if (header.IDE != CAN_ID_STD ||
        header.RTR != CAN_RTR_DATA ||
        header.DLC > CAN_FRAME_MAX_DATA_LEN)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    frame.id = header.StdId;
    frame.len = (uint8_t)header.DLC;
    *out_frame = frame;

    return PROJECT_OK;
}

void HAL_CAN_TxMailbox0CompleteCallback(CAN_HandleTypeDef *handle)
{
    if (handle == &hcan)
    {
        ++tx_complete_count;
    }
}

void HAL_CAN_TxMailbox1CompleteCallback(CAN_HandleTypeDef *handle)
{
    if (handle == &hcan)
    {
        ++tx_complete_count;
    }
}

void HAL_CAN_TxMailbox2CompleteCallback(CAN_HandleTypeDef *handle)
{
    if (handle == &hcan)
    {
        ++tx_complete_count;
    }
}

__weak void BSP_CAN_OnRxPendingFromISR(void)
{
}

void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *handle)
{
    if (handle != &hcan)
    {
        return;
    }

    (void)HAL_CAN_DeactivateNotification(handle, CAN_IT_RX_FIFO0_MSG_PENDING);
    BSP_CAN_OnRxPendingFromISR();
}

void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *handle)
{
    if (handle == &hcan)
    {
        last_irq_error = HAL_CAN_GetError(handle);
    }
}

