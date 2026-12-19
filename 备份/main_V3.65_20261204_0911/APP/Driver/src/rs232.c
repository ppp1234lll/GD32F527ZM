
#include "./Driver/inc/rs232.h"
#include "bsp.h"
#include "appconfig.h"

/*
    11、RS232：串口3 ,波特率9600
            RS232_TX : PC10 (MCU侧UART3_TX)
            RS232_RX : PC11 (MCU侧UART3_RX)
    注: RS232为全双工接口，无需485那样的RE方向控制引脚
*/

#if (configUSE_RS232 == 1)

// RS232相关定义，根据实际使用修改为对应的串口
#define RS232_UARTx                 UART3
#define RS232_CONFIG                bsp_InitUart3
#define RS232_SEND_BUFF             uart3_send_str
#define RS232_DMA_DISABLE           uart3_disable_dma
#define RS232_DMA_ENABLE            uart3_enable_dma
#define RS232_RECV_BUFF             uart3_rx_get_frame

uint8_t *g_rs232_tx_buff = NULL;
uint8_t *g_rs232_rx_buff = NULL;
uint8_t g_rs232_rx_len = 0;

/*
*********************************************************************************************************
*    函 数 名: RS232_Init
*    功能说明: RS232初始化函数
*    形    参: baudrate RS232波特率
*    返 回 值: 无
*********************************************************************************************************
*/
void RS232_Init(uint32_t baudrate)
{
    RS232_CONFIG(baudrate);
}

/*
*********************************************************************************************************
*    函 数 名: RS232_ReConfig
*    功能说明: 重新配置RS232的串口参数
*    形    参: config 串口配置结构体
*    返 回 值: 无
*********************************************************************************************************
*/
void RS232_ReConfig(rs232_config_t *config)
{
    RS232_DMA_DISABLE();
    usart_receive_config(RS232_UARTx, USART_RECEIVE_DISABLE);
    usart_transmit_config(RS232_UARTx, USART_TRANSMIT_DISABLE);

	// 配置数据位
	if (config->data_bits == 8)
		usart_word_length_set(RS232_UARTx, USART_WL_8BIT);
	else if (config->data_bits == 9)
		usart_word_length_set(RS232_UARTx, USART_WL_9BIT);

	// 配置停止位
	if (config->stop_bits == 2.0f)
		usart_stop_bit_set(RS232_UARTx, USART_STB_2BIT);
	else if (config->stop_bits == 1.0f)
		usart_stop_bit_set(RS232_UARTx, USART_STB_1BIT);
	else if (config->stop_bits == 0.5f)
		usart_stop_bit_set(RS232_UARTx, USART_STB_0_5BIT);
	else if (config->stop_bits == 1.5f)
		usart_stop_bit_set(RS232_UARTx, USART_STB_1_5BIT);

	// 配置校验位
	if (config->parity == 0)
		usart_parity_config(RS232_UARTx, USART_PM_NONE);
	else if (config->parity == 1)
		usart_parity_config(RS232_UARTx, USART_PM_ODD);
	else if (config->parity == 2)
		usart_parity_config(RS232_UARTx, USART_PM_EVEN);

    usart_baudrate_set(RS232_UARTx, config->baudrate);

    usart_receive_config(RS232_UARTx, USART_RECEIVE_ENABLE);
    usart_transmit_config(RS232_UARTx, USART_TRANSMIT_ENABLE);
    RS232_DMA_ENABLE();
}
/*
*********************************************************************************************************
*    函 数 名: rs232_send_str
*    功能说明: RS232发送数据。
*    形    参:
    *    @data        : 数据指针
    *    @len         : 发送数据长度
*    返 回 值: 无
*********************************************************************************************************
*/
void rs232_send_str(uint8_t *data, uint16_t len)
{
    /* RS232为全双工接口，无需方向切换，直接发送 */
    RS232_SEND_BUFF(data, len);
}

/*
*********************************************************************************************************
*    函 数 名: rs232_test
*    功能说明: RS232回环测试
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rs232_test(void)
{
    uint8_t *rs232_test = NULL;
    while(1)
    {
//        rs232_send_str((uint8_t*)"rs232_test\n",11);
        rs232_test = RS232_RECV_BUFF();
        if(rs232_test != NULL)
            RS232_SEND_BUFF(rs232_test, strlen((const char*)rs232_test));
        delay_ms(1000);
    }
}
#endif


