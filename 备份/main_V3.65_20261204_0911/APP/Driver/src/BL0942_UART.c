/********************************************************************************
* @File name  : BL0942电能计量驱动
* @Description: UART通信
* @Author     : ZHLE
*  Version Date        Modification Description
*  2026-11-25 zb/zh  BL0942 串口由串口3(PD9/PD8) 改串口7(USART7_TX PE1 / USART7_RX PE0，AF8)，
*                    初始化/发送改接 bsp_InitUart7/uart7_send_str
*  V1.1 2026-11-25 zb/zh  简化采集状态机：结构体9字段精简为6字段，checksum 改局部变量，
*                        send/result/overtime 合并为 state，auto_cmd/repeat/flag 更名
*                        修正 retry 被内部发送函数清零导致无法计次的问题
*  V1.2 2026-11-25 zb/zh  参考 BL0910_SPI.c 重构：删除分析/重试等中间函数，改 send_cmd 周期触发；
*                        中断接收帧在 work_process 内直接校验归类，结构体精简为4字段
*  V1.3 2026-11-25 zb/zh  恢复本地接收数组 sg_bl0942_buff[]：中断帧先拷贝再解析，避免被下次接收覆盖
*  V1.4 2026-11-25 zb/zh  接收帧拷贝改由 UART7 驱动的 uart7_rx_copy_frame() 完成，本文件不再 memcpy
*  V1.5 2026-11-25 zb/zh  撤销 UART7 侧改动，改用本文件静态函数 bl0942_rx_copy_frame() 封装帧拷贝
*  V1.6 2026-11-25 zb/zh  按 BL0942_SPI.c 方式重构数据归类：解析函数只返回校验结果和原始数据，
*                        work_process 按采集项调用 det_set_total_energy_bl0942()；修正未定义的寄存器宏
*  V1.7 2026-11-25 zb/zh  读写寄存器函数签名与 BL0942.h 声明统一，消除参数类型/个数冲突
*  V1.8    2026-11-26   zb/zh     临时诊断：bl0942_init 初始化后循环发送0x55，确认 UART7 TX(PE1) 是否有波形
*  V1.9    2026-11-26   zb/zh     bl0942_rx_copy_frame 改全局函数，供 UART7 中断收到数据后立刻调用
*  V1.10   2026-11-26   zb/zh     bl0942_rx_copy_frame 增加 size 越界防护，超过 sg_bl0942_buff 容量时截断
********************************************************************************/

#include "./Driver/inc/BL0942.h"
#include "bsp.h"
#include "./Task/inc/det.h"

/*
	7、单相计量芯片: 串口7，波特率4800，
	   引脚分配为：  USART7_TX： PE1
                    USART7_RX： PE0

实际电压值(V) = [电压有效值寄存器值*Vref*(R8+R9+R10+R11+R12)]/[73978*R7*1000]

电压系数Kv  = [73978*R7*1000]/[Vref*(R25+R26+R35+R36+R37)]
					 = [73978*(24.9)*1000]/[1.218*(20000*5)]
					 = 1842077100 / 121800
					 = 15123.786


实际电流值(A) = [电流有效值寄存器值*Vref] / [305978*Gain_I*(R5)*1000/Rt]

电流系数 Ki  = [305978*(R5)*1000/Rt] / [Vref*Gain_I]
						= [305978*1*(2.2)*1000/1000] / [1.218*16]
						= 552669.62/16 (A)
						= 34.542   (mA)

实际有功功率值(W) = [有功功率寄存器值*Vref*Vref*(R8+R9+R10+R11+R12)]/
										[3537*(R5*1000/Rt)*R7*1000]
功率系数Kp = [3537*(R5*1000/Rt)*R7*1000]/[Vref*Vref*(R8+R9+R10+R11+R12)]
           = [3537*(2.2*1000/1000)*24.9*1000]/[1.218*1.218*(20000*5)]
					 = [3537*2.2*24.9]/[1.218*1.218*(20*5)]
					 = 193756860 / 148352.4
					 = 1306.058 /16
					 = 81.629
*/

/* 参考 BL0910_SPI 的极简结构，waiting/reg 为 UART 中断异步接收所需 */
struct bl0942_data_t {
	uint8_t flag;       /* 采集项：1-电流 2-电压 3-有功功率 4-用电量，收到回应后递增 */
	uint8_t send_cmd;   /* 1-周期到，请求发起下一条命令；0-无请求 */
	uint8_t waiting;    /* 1-已发读命令，等待串口中断回应；0-空闲 */
	uint8_t reg;        /* 当前读寄存器，用于校验和数据归类 */
};

/* 接收帧先拷入本地数组再解析，避免被串口7中断缓冲的下一次接收覆盖 */
static uint8_t sg_bl0942_buff[16] = {0};
struct bl0942_data_t sg_bl0942data_t = {0};

/* 接口与参数 */
#define BL0942_BAUDRATE             (4800)
#define BL0942_USART_INIT(baudrate) bsp_InitUart7(baudrate)
#define BL0942_SEND_STR(buff,len) 	uart7_send_str(buff,len)

/* 宏定义数据 */
#define BL0942_DET_NUM   		4  		  // 采集次数
#define BL0942_TIME_OUT  		200 		// 等待回应超时 200ms
#define BL0942_SEND_TIME   	100 	  // 发送间隔 100ms

/*
*********************************************************************************************************
*    函 数 名: bl0942_init
*    功能说明: 初始化
*    形    参:
*    返 回 值:
*********************************************************************************************************
*/
void bl0942_init(void)
{
	BL0942_USART_INIT(BL0942_BAUDRATE);

	/* 写命令使能 */
	bl0942_write_enable_function(1);
	delay_ms(50);
	bl0942_set_gain_function();  // 设置增益
	delay_ms(50);

	/* 写命令失能 */
	bl0942_write_enable_function(0);
	delay_ms(100);
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_write_reg_function
*    功能说明: 写寄存器
*    形    参:
*    返 回 值:
*********************************************************************************************************
*/
void bl0942_write_reg_function(uint8_t reg,uint8_t *data, uint8_t len)
{
	uint8_t buff[64] = {0};
	uint8_t index = 0;
	uint8_t checksum = 0;

	buff[0] = BL0942_CMD_WRITE;
	buff[1] = reg;

	for(index=0; index<len; index++)
		buff[2+index] = data[index];

	/* 计数和校验 */
	for(index=0; index<(2+len); index++)
		checksum += buff[index];

	/* 填充和校验 */
	buff[2+len] = 0xff - checksum;

	BL0942_SEND_STR(buff,3+len);
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_read_reg_function
*    功能说明: 发送寄存器读取命令，回应由串口中断接收后统一处理
*    形    参: @reg		: 寄存器值
*    返 回 值: 1-命令已发出；数据由中断接收后异步校验，不使用 data 出参
*********************************************************************************************************
*/
uint8_t bl0942_read_reg_function(uint8_t reg, uint32_t *data)
{
	uint8_t buff[2] = {0};

	buff[0] = BL0942_CMD_READ;
	buff[1] = reg;

	sg_bl0942data_t.reg = reg;
	sg_bl0942data_t.waiting = 1;

	BL0942_SEND_STR(buff,sizeof(buff));
	return 1;
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_rx_copy_frame
*    功能说明: 将串口7 DMA 收到的回应帧拷入本地接收数组（由 UART7 中断直接调用）
*    形    参: @frame : UART7 接收缓冲区指针
*              @size  : 本帧长度，超过 sg_bl0942_buff 容量时按容量截断
*    返 回 值: 无
*********************************************************************************************************
*/
void bl0942_rx_copy_frame(uint8_t *frame,uint8_t size)
{
	if(frame == NULL)
		return;

	if(size > sizeof(sg_bl0942_buff))
		size = sizeof(sg_bl0942_buff);

	memcpy(sg_bl0942_buff, frame, size);
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_parse_frame
*    功能说明: 校验中断接收帧并解析24位数据，仅做校验与解析，数据归类由 work_process 完成
*    形    参: @buff	: 串口7中断收到的4字节回应帧
*              @data	: 解析出的24位寄存器值
*    返 回 值: 1-校验通过 0-校验失败
*********************************************************************************************************
*/
static uint8_t bl0942_parse_frame(uint8_t *buff, uint32_t *data)
{
	uint8_t  index = 0;
	/* BL0942 读回应校验包含命令字和寄存器地址 */
	uint8_t  checksum = BL0942_CMD_READ + sg_bl0942data_t.reg;

	for(index=0; index<3; index++)
		checksum += buff[index];

	if(buff[3] != (uint8_t)(0xff - checksum))
		return 0;

	*data = ((uint32_t)buff[2]<<16) | ((uint32_t)buff[1]<<8) | buff[0];
	return 1;
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_run_timer_function
*    功能说明: 运行计时：周期到请求发命令，等待回应超时则放弃本次
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bl0942_run_timer_function(void)
{
	static uint16_t send_time = 0;
	static uint16_t wait_time = 0;

	if(sg_bl0942data_t.waiting)
	{
		if((++wait_time) >= BL0942_TIME_OUT)
		{
			wait_time = 0;
			sg_bl0942data_t.waiting = 0;  /* 丢帧则本次跳过，下周期重采 */
		}
		send_time = 0;
	}
	else
	{
		wait_time = 0;
		if((++send_time) >= BL0942_SEND_TIME)
		{
			send_time = 0;
			sg_bl0942data_t.send_cmd = 1;
		}
	}
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_work_process_function
*    功能说明: 工作进程：处理中断回应帧，按周期依次发起采集命令
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bl0942_work_process_function(void)
{
	uint8_t *frame = uart7_rx_get_frame();
	uint32_t data = 0;

	/* 串口7 DMA 空闲中断收到回应帧（数据已在中断里拷贝到 sg_bl0942_buff） */
	if((frame != NULL) && sg_bl0942data_t.waiting)
	{
		sg_bl0942data_t.waiting = 0;

		/* 参考 BL0942_SPI.c：校验通过后按采集项直接归类 */
		if(bl0942_parse_frame(sg_bl0942_buff, &data))
		{
			switch(sg_bl0942data_t.flag)
			{
				case 1:  /* 电流 */
					det_set_total_energy_bl0942(1,data);
					break;
				case 2:  /* 电压 */
					det_set_total_energy_bl0942(0,data);
					break;
				case 3:  /* 有功功率，Bit[23]为符号位 */
					if((data&0x00800000) == 0x00800000)
						data = ((~data)+1) & 0x007FFFFF;
					else
						data &= 0x007FFFFF;
					det_set_total_energy_bl0942(2,data);
					break;
				case 4:  /* 用电量 */
					det_set_total_energy_bl0942(3,data);
					break;
				default: break;
			}
		}

		if(++sg_bl0942data_t.flag > BL0942_DET_NUM)
			sg_bl0942data_t.flag = 1;
	}

	/* 周期到且空闲：按采集项发起下一条读命令 */
	if(sg_bl0942data_t.send_cmd && !sg_bl0942data_t.waiting)
	{
		sg_bl0942data_t.send_cmd = 0;
		switch(sg_bl0942data_t.flag)
		{
			case 1: bl0942_read_reg_function(BL0942_I_RMS,NULL); break;   // 电流
			case 2: bl0942_read_reg_function(BL0942_V_RMS,NULL); break;   // 电压
			case 3: bl0942_read_reg_function(BL0942_WATT,NULL); break;    // 有功功率
			case 4: bl0942_read_reg_function(BL0942_CF_CNT,NULL); break;  // 用电量
			default: break;
		}
	}
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_write_enable_function
*    功能说明: 写使能控制函数
*    形    参: @cmd		: 0-失能 1-使能
*    返 回 值: 无
*********************************************************************************************************
*/
void bl0942_write_enable_function(uint8_t cmd)
{
	uint8_t buff[3] = {0};

	if(cmd == 1)
	{
		buff[0] = 0x55;
		buff[1] = 0x00;
		buff[2] = 0x00;
		bl0942_write_reg_function(BL0942_US_WRPROT_REG,buff,3);
	}
	else
	{
		buff[0] = 0x00;
		buff[1] = 0x00;
		buff[2] = 0x00;
		bl0942_write_reg_function(BL0942_US_WRPROT_REG,buff,3);
	}
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_set_gain_function
*    功能说明: 设置增益寄存器
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bl0942_set_gain_function(void)
{
	uint8_t gain_buff[3] = {0};

	gain_buff[0] = BL0942_GAIN_1;  // 电流通道

	bl0942_write_reg_function(BL0942_GAIN_CR,gain_buff,3);
	delay_ms(50);
}

/*
*********************************************************************************************************
*    函 数 名: bl0942_test
*    功能说明: 电压、电流测试
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bl0942_test(void)
{
	bl0942_read_reg_function(BL0942_FREQ,NULL);  // 默认值是0x4E20
	delay_ms(200);
	bl0942_read_reg_function(BL0942_OT_FUNX,NULL);  // 默认值是0x24
	delay_ms(200);
	bl0942_read_reg_function(BL0942_MODE,NULL);  // 默认值是0x87
	delay_ms(200);
	bl0942_read_reg_function(BL0942_GAIN_CR,NULL);  // 默认值是0x2
	delay_ms(200);
	while(1)
	{
		bl0942_work_process_function();	// 数据获取函数
		delay_ms(100);
	}
}
