
#include "./Driver/inc/rs485_2.h"
#include "bsp.h"
#include "appconfig.h"

/*
    5、485通信端口2：串口5 ,波特率9600    
            485_TX : PC6
            485_RX : PC7
            485_RE : PD15    
*/

#if (configUSE_RS485_CH2 == 1)

// 485端口2相关定义，根据实际使用修改为对应的串口
#define RS485_2_UARTx                 USART5
#define RS485_2_CONFIG                bsp_InitUsart5
#define RS485_2_SEND_BUFF             usart5_send_str
#define RS485_2_DMA_DISABLE           usart5_disable_dma
#define RS485_2_DMA_ENABLE            usart5_enable_dma
#define RS485_2_RECV_BUFF             usart5_rx_get_frame

#define RS485_2_RE_GPIO_CLK           RCU_GPIOD
#define RS485_2_RE_GPIO_PORT          GPIOD
#define RS485_2_RE_PIN                GPIO_PIN_15

uint8_t *g_rs485_2_tx_buff = NULL;
uint8_t *g_rs485_2_rx_buff = NULL;
uint8_t g_rs485_2_rx_len = 0;

#define RS485_2_RE_SET()    gpio_bit_set(RS485_2_RE_GPIO_PORT, RS485_2_RE_PIN)     // RE 引脚置高
#define RS485_2_RE_RESET()  gpio_bit_reset(RS485_2_RE_GPIO_PORT, RS485_2_RE_PIN)  // RE 引脚置低

/*
*********************************************************************************************************
*    函 数 名: RS485_2_Init
*    功能说明: 485端口2初始化函数
*    形    参: baudrate 485波特率
*    返 回 值: 无
*********************************************************************************************************
*/
void RS485_2_Init(uint32_t baudrate)
{
    RS485_2_GPIO_Init();
    RS485_2_CONFIG(baudrate);
}

/*
*********************************************************************************************************
*    函 数 名: RS485_2_GPIO_Init
*    功能说明: 初始化485端口2的RE引脚GPIO 
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void RS485_2_GPIO_Init(void)
{
    rcu_periph_clock_enable(RS485_2_RE_GPIO_CLK);

    gpio_mode_set(RS485_2_RE_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_PULLUP, RS485_2_RE_PIN);
    gpio_output_options_set(RS485_2_RE_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, RS485_2_RE_PIN);
}
/*
*********************************************************************************************************
*    函 数 名: RS485_2_ReConfig
*    功能说明: 重新配置485端口2的串口参数
*    形    参: config 串口配置结构体
*    返 回 值: 无
*********************************************************************************************************
*/
void RS485_2_ReConfig(rs485_2_config_t *config)
{
    RS485_2_DMA_DISABLE();
    usart_receive_config(RS485_2_UARTx, USART_RECEIVE_DISABLE);
    usart_transmit_config(RS485_2_UARTx, USART_TRANSMIT_DISABLE);    
    
	// 配置数据位
	if (config->data_bits == 8)
		usart_word_length_set(RS485_2_UARTx, USART_WL_8BIT);
	else if (config->data_bits == 9) 
		usart_word_length_set(RS485_2_UARTx, USART_WL_9BIT);

	// 配置停止位
	if (config->stop_bits == 2.0f) 
		usart_stop_bit_set(RS485_2_UARTx, USART_STB_2BIT);
	else if (config->stop_bits == 1.0f) 
		usart_stop_bit_set(RS485_2_UARTx, USART_STB_1BIT);
	else if (config->stop_bits == 0.5f) 
		usart_stop_bit_set(RS485_2_UARTx, USART_STB_0_5BIT);
	else if (config->stop_bits == 1.5f) 
		usart_stop_bit_set(RS485_2_UARTx, USART_STB_1_5BIT);

	// 配置校验位
	if (config->parity == 0) 
		usart_parity_config(RS485_2_UARTx, USART_PM_NONE);
	else if (config->parity == 1) 
		usart_parity_config(RS485_2_UARTx, USART_PM_ODD);
	else if (config->parity == 2) 
		usart_parity_config(RS485_2_UARTx, USART_PM_EVEN);
        
    usart_baudrate_set(RS485_2_UARTx, config->baudrate);

    usart_receive_config(RS485_2_UARTx, USART_RECEIVE_ENABLE);
    usart_transmit_config(RS485_2_UARTx, USART_TRANSMIT_ENABLE); 
    RS485_2_DMA_ENABLE();
}
/*
*********************************************************************************************************
*    函 数 名: rs485_2_send_str
*    功能说明: rs485端口2发送数据。
*    形    参:  
    *    @data        : 数据指针
    *    @len        : 发送数据长度
*    返 回 值: 无
*********************************************************************************************************
*/
void rs485_2_send_str(uint8_t *data, uint16_t len)
{
    RS485_2_RE_SET();
    RS485_2_SEND_BUFF(data, len);

    /* DMA发送完成仅表示最后一个字节已写入DR，还需等其真正移位输出后再释放总线，
       否则末字节（CRC高字节）会被截断，控制器会因CRC校验失败而不应答 */
    while (RESET == usart_flag_get(RS485_2_UARTx, USART_FLAG_TBE))
    {
    }
    delay_ms(2);

    RS485_2_RE_RESET();
}

/*
*********************************************************************************************************
*    函 数 名: rs485_2_test
*    功能说明: 485端口2通信测试(中断接收 + 回环)
*              1. 上电先主动发送一帧测试数据, 便于用串口助手/示波器确认发送链路
*              2. 接收由USART5中断(DMA+接收超时)完成, 收到一帧后原样回发
*              3. 测试时间为RS485_2_TEST_TIME_MS, 到时返回, 不影响程序继续正常启动
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rs485_2_test(void)
{ 
    uint8_t *rx_buff;
    uint8_t  tx_buff[] = "RS485_2 TEST\r\n";

    /* 上电先主动发送一帧, 确认发送方向(RE)控制与硬件链路 */
    rs485_2_send_str(tx_buff, sizeof(tx_buff) - 1);

    while (1)
    {
        /* 中断+DMA接收, 取到一帧就原样回发 */
        rx_buff = RS485_2_RECV_BUFF();
        if (rx_buff != NULL)
        {
            rs485_2_send_str(rx_buff, strlen((const char *)rx_buff));
        }

        FeedFwdgt();        /* 测试阶段需喂狗, 否则约12s后看门狗复位 */
        delay_ms(1000);
    }
}
#endif


