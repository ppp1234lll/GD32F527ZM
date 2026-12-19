/*
*********************************************************************************************************
*    函 数 名: 485透传任务
*    功能说明: dtu.c
*    形    参: V1.1
*    返 回 值: 创建收发队列/信号量，透传485数据
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    初始
*        V1.1    2026-11-21   zb/zh    dtu_init_function()、RS485_Init() 改在 dtu_task_function() 内执行
*                                      （原先在调度器启动前调用，临界区导致 BASEPRI 卡死、定时器中断被屏蔽）
*        V1.2    2026-11-23   zb/zh    485 单端口后透传收发统一走端口1(rs485_send_str)
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./Task/inc/dtu.h"
#include "main.h"

// 全局RS485配置变量
rs485_config_t g_rs485_config = {
    9600,    // 默认波特率
    8,       // 默认数据位
    0,       // 默认无校验
    1        // 默认停止位
};
#define DTU_QUEUE_SIZE 			1
#define DTU_TX_BUFF_SIZE 		64
#define DTU_RX_BUFF_SIZE 		512

// 创建队列，用于接收DTU指令
QueueHandle_t dtu_tx_q = NULL;  // 发送队列句柄
QueueHandle_t dtu_rx_q = NULL;  // 接收队列句柄

// 队列数据缓冲区
uint8_t dtu_tx_buf[DTU_TX_BUFF_SIZE ];
uint8_t dtu_rx_buf[DTU_RX_BUFF_SIZE ];

// DTU配置更新信号量
SemaphoreHandle_t dtu_config_sem = NULL;

/*
*********************************************************************************************************
*    函 数 名: dtu_init_function
*    功能说明: 创建485通信所需的队列和信号量(幂等)
*              必须在485串口接收中断使能之前调用, 否则中断会向NULL队列发送导致断言/HardFault
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void dtu_init_function(void)
{
	if (dtu_config_sem == NULL) {
		dtu_config_sem = xSemaphoreCreateBinary();
	}
	if (dtu_tx_q == NULL) {
		dtu_tx_q = xQueueCreate(DTU_QUEUE_SIZE, sizeof(void *));
		configASSERT(dtu_tx_q);
	}
	if (dtu_rx_q == NULL) {
		dtu_rx_q = xQueueCreate(DTU_QUEUE_SIZE, sizeof(void *));
		configASSERT(dtu_rx_q);
	}
}

/*
*********************************************************************************************************
*    函 数 名: dtu_task_function
*    功能说明: 透传任务函数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void dtu_task_function(void)
{
	uint8_t *message_ptr;

	/* 调度器已启动，在任务上下文里创建队列/信号量，临界区能正常进出 */
	dtu_init_function();

#if (configUSE_RS485_CH1 == 1)
	/* 队列建好之后再初始化485并使能串口中断，保证 ISR 里 xQueueSend 时队列已存在 */
	RS485_Init(g_rs485_config.baudrate);
#endif

	while(1)
	{
		// 检查DTU配置是否更改
		if (xSemaphoreTake(dtu_config_sem, 0) == pdTRUE)
		{
#if (configUSE_RS485_CH1 == 1)
			RS485_ReConfig(&g_rs485_config);
#endif
		}

#if (configUSE_RS485_TRANSPARENT == 1)
		/* 透传走485端口1 */
		if (xQueueReceive(dtu_tx_q, &message_ptr, 0) == pdTRUE)
		{
			uint8_t len = message_ptr[0];
			if (len > 0)
				rs485_send_str(message_ptr + 1, len);
		}
#endif
		vTaskDelay(pdMS_TO_TICKS(20));
	}
}

/*
*********************************************************************************************************
*    函 数 名: dtu_get_rs485_config_function
*    功能说明: 获取485配置信息
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void *dtu_get_rs485_config_function(void)
{
	return (&g_rs485_config);
}

/*
*********************************************************************************************************
*    函 数 名: dtu_transmit_enqueue
*    功能说明: 将数据拷贝到发送缓冲区并入队，供外部模块调用，无需直接访问 dtu_tx_buf
*    形    参:  data: 数据指针, len: 数据长度
*    返 回 值: pdTRUE 成功, pdFALSE 队列满
*********************************************************************************************************
*/
BaseType_t dtu_transmit_enqueue(uint8_t *data, uint16_t len)
{
	/* dtu_task 未完成初始化就被调用时，先惰性创建队列，避免向 NULL 队列发送 */
	if (dtu_tx_q == NULL)
	{
		dtu_init_function();
	}

	if (len > DTU_TX_BUFF_SIZE - 1)
		return pdFALSE;

	dtu_tx_buf[0] = len;
	memcpy(dtu_tx_buf + 1, data, len);

	return xQueueSend(dtu_tx_q, &dtu_tx_buf, 0);
}

/*
*********************************************************************************************************
*    函 数 名: dtu_get_receive_data
*    功能说明: 将接收到的数据存入485流缓冲区。
*    形    参:  
*    @data        : 数据指针
*    @len         : 数据长度
*    返 回 值: 无
*********************************************************************************************************
*/
void dtu_get_receive_data(uint8_t *data, uint16_t len)
{
#if (configUSE_RS485_TRANSPARENT == 1)
    uint8_t   *rx_msg = dtu_rx_buf;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;

    if ((data == NULL) || (len == 0) || (len > DTU_RX_BUFF_SIZE - 1))
        return;
    if (dtu_rx_q == NULL)   /* 队列未创建时丢弃, 禁止向NULL队列发送 */
        return;

    dtu_rx_buf[0] = (uint8_t)len;
    memcpy(dtu_rx_buf + 1, data, len);
    /* 队列元素是缓冲区指针，必须传指针变量的地址，不能直接传数组首地址 */
    xQueueSendFromISR(dtu_rx_q, &rx_msg, &xHigherPriorityTaskWoken);

    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
#else
    (void)data;
    (void)len;
#endif
}
