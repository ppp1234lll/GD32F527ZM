#ifndef _DTU_H_
#define _DTU_H_

#include "./SYSTEM/sys/sys.h"
#include "FreeRTOS.h"
#include "stream_buffer.h"
#include "semphr.h"

extern SemaphoreHandle_t dtu_config_sem;
extern QueueHandle_t dtu_tx_q;
extern QueueHandle_t dtu_rx_q;

/* 提供给其他C文件调用的函数 */
void dtu_init_function(void);            /* 创建通信队列/信号量(幂等) */
void dtu_task_function(void);

void *dtu_get_rs485_config_function(void);
BaseType_t dtu_transmit_enqueue(uint8_t *data, uint16_t len);
void dtu_get_receive_data(uint8_t *data, uint16_t len);        /* 485端口2(透传)接收入队 */

#endif // _DTU_H_
