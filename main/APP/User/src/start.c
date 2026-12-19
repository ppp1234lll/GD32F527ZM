/*
*********************************************************************************************************
*    函 数 名: 系统启动初始化
*    功能说明: start.c
*    形    参: V1.17
*    返 回 值: 按顺序初始化各硬件模块
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    增加 demo_spi_flash.h 引用，消除 DemoSpiFlash() 隐式声明警告
*        V1.1    2026-11-23   zb/zh    恢复 GPS(ATGM336H) 串口初始化 bsp_InitUart_GPS(9600)
*        V1.2    2026-11-23   zb/zh    恢复继电器 bsp_InitRelay() 与风扇 bsp_InitFan() 初始化调用
*        V1.3    2026-11-26   zb/zh    增加 sdcard.h 引用并调用 sd_card_init_all() 初始化 TF 卡
*        V1.4    2026-11-26   zb/zh    改为开机 TF 卡自检 sd_test_init()，不创建额外测试任务
*        V1.5    2026-11-27   zb/zh    开机 TF 卡初始化改由 sd_fs_init() 完成(原 DemoFatfs() 会阻塞在串口菜单)；
*                                      新增 sd_task 每 500ms 读 CD(PA15) 检测插拔并自动重挂载
*        V1.6    2026-11-27   zb/zh    gsm_task 增加 configUSE_ECM_TEST 分支，验证模式改跑 ECM 拨号任务
*        V1.7    2026-11-27   zb/zh    新增 vAssertCalled 实现：断言时打印任务名与剩余堆，便于定位卡死
*        V1.8    2026-11-27   zb/zh    gsm_task 增加 configUSE_ECM_COMM 分派(ECM 任务/AT 任务/拨号验证)
*        V1.9    2026-11-28   zb/zh    新增 cam_tunnel_task 创建(4G 内网穿透隧道客户端, 优先级 4, 堆栈 1024)
*        V1.10   2026-11-30   zb/zh    新增 vApplicationStackOverflowHook: 任务栈溢出时打印任务名(FreeRTOSConfig.h
*                                      同时打开 configCHECK_FOR_STACK_OVERFLOW=2), 定位 queue.c 断言后卡死
*        V1.11   2026-12-01   zb/zh    增加 demo_ov5640.h 引用，configUSE_OV5640=1 时执行摄像头开机自检
*        V1.12   2026-12-01   zb/zh    创建箱门拍照上报任务 door_photo_task_create()(configUSE_DOOR=1 时)
*        V1.13   2026-12-02   zb/zh    初始化电磁锁 elock_init()（PB1 控制/PB0 反馈）
*        V1.14   2026-12-02   zb/zh    初始化平台报文加密 crypto_init()（LKT4305 SPI4 探测与参数加载）
*        V1.15   2026-12-03   zb/zh    crypto_init() 与驱动自检移至 start_task 中 littlefs 挂载后执行；START_STK_SIZE 512->1024 防日志恢复栈溢出
*        V1.16   2026-12-05   zb/zh    系统状态灯提前到 start_task 第一句点亮(原在最后创建的 app_task 里，初始化 10s 以上才闪)；
*                                      新增 [BOOT] 打点打印各初始化步骤相对上电时刻与单步耗时
*        V1.17   2026-12-08   zb/zh    crypto_test() 移出驱动自检条件，开机固定执行 SM4 芯片回环与 Base64 自检
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./User/inc/start.h"
#include "./Task/inc/door_photo.h"
#include "main.h"
#include "demo_sdio.h"
#include "demo_ov5640.h"
#include "sd_fs.h"

ChipID_t g_chipid_t;  // 芯片ID

/*
*********************************************************************************************************
*    函 数 名: start_bsp_init
*    功能说明: 初始化所有的硬件设备
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void start_bsp_init(void)
{
    cJSON_Hooks hook;                // 初始化JSON 

    bsp_InitFwdgt(FWDGT_PSC_DIV64,6000);    // 初始化阶段看门狗放宽到约12s，系统启动完成后再收窄到2s
    start_get_device_id();              // 获取本机ID
    my_mem_init(SRAMIN);              // 内存初始化
    
    hook.malloc_fn = mymalloc_sramin;// 内存分配
    hook.free_fn   = myfree_sramin;  // 内存释放
    cJSON_InitHooks(&hook);          // 初始化自定义的内存分配和释放函数

    bsp_Init_DWT();                  // 初始化DWT
    bsp_InitLed();                   // LED初始化（已测试）
#if (configUSE_RELAY == 1)
    bsp_InitRelay();                 // 继电器初始化(PC8/PC9/PA8)
#endif
    elock_init();                    // 电磁锁初始化(PB1 控制/PB0 反馈)
#if (configUSE_EXT_FAN == 1)
    bsp_InitFan();                   // 风扇初始化(PG0/PG1)
#endif
    bsp_InitRTC();                   // RTC初始化 (已测试)   
#if (configUSE_EXT_GPS == 1)
    bsp_InitUart_GPS(9600); // GPS初始化(串口4: TX PC12 / RX PD2)
#endif
    bsp_InitADC();                   // ADC初始化

    bsp_InitTimers(TIMER1, 1000, 6, 0);
    bsp_InitTimers(TIMER2, 1000, 6, 0);
    bsp_InitTimers(TIMER5, 1, 6, 0);
    bsp_InitTimers(TIMER6, 1, 6, 0);
    
    ebtn_APP_Keys_Init();            // 初始化按键模块（已测试）
    FeedFwdgt();                     // 初始化过程分阶段喂狗

#if (configUSE_AHT20 == 1)
    aht20_init();                    // 温湿度初始化
#endif
    
#if (configUSE_TILT == 1)
    hal_lis3dh_init(true);           // 陀螺仪初始化 IIC
#endif
    bl0942_init();           // 电能检测初始化
    bl0910_init();

    bsp_InitSPIBus();
    bsp_InitSFlash();        // SPI Flash 检测/初始化可能较慢
    

    /* TF卡：SD 卡初始化(SDIO 硬件 + CD(PA15) 检测) + FatFs 初始化(识别卡并挂载逻辑盘 0)，
       未插卡时只初始化 SDIO 外设，插卡后由 sd_task 自动识别并挂载，全程不阻塞 */
    sd_fs_init();

#if (configUSE_OV5640 == 1)
    ov5640_test_init();             // OV5640 摄像头自检(测试用，默认关闭)
#endif

    FeedFwdgt();
}

/*
*********************************************************************************************************
*    函 数 名: start_get_device_id
*    功能说明: 获取本机ID
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void start_get_device_id(void)
{
    volatile uint32_t addr = 0X1FFF7A10;
    
    g_chipid_t.id[0] = *(__I uint32_t *)(addr + 0x00);
    g_chipid_t.id[1] = *(__I uint32_t *)(addr + 0x04);
    g_chipid_t.id[2] = *(__I uint32_t *)(addr + 0x08);
}

/*
*********************************************************************************************************
*    函 数 名: start_get_device_id_hex
*    功能说明: 获取本机ID,十六进制表示
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void start_get_device_id_hex(uint32_t *id)
{
    id[0] = g_chipid_t.id[0];
    id[1] = g_chipid_t.id[1];
    id[2] = g_chipid_t.id[2];
}

/*
*********************************************************************************************************
*    函 数 名: start_get_device_id_str
*    功能说明: 获取本机ID,字符串表示
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void start_get_device_id_str(uint8_t *str)
{
    sprintf((char*)str,"%04X%04X%04X",g_chipid_t.id[0],g_chipid_t.id[1],g_chipid_t.id[2]);
}

/******************************************************************************************************/
/*FreeRTOS配置*/

/* START_TASK 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define START_TASK_PRIO                 2        
#define START_STK_SIZE                  1024     /* log_init 异常恢复路径静态栈深约 3064B，需 >=4KB */
TaskHandle_t StartTask_Handler;          
void start_task(void *pvParameters);     

/* ALARM线程 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define ALARM_TASK_PRIO                 17       
#define ALARM_STK_SIZE                  512       /* 静态栈深 296B，2KB 留 >6 倍余量 */
TaskHandle_t ALARM_Task_Handler;     
void alarm_task(void *pvParameters); 

/* APP线程 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define APP_TASK_PRIO                   16       
#define APP_STK_SIZE                    2048      /* 静态栈深 3256B，8KB 留 2.5 倍余量 */
TaskHandle_t APP_Task_Handler;     
void app_task(void *pvParameters); 

/* ETH线程 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define ETH_TASK_PRIO                   13      
#define ETH_STK_SIZE                    1024     
TaskHandle_t ETH_Task_Handler;          
void eth_task(void *pvParameters);      

/* 检测线程 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define DET_TASK_PRIO                   12      
#define DET_STK_SIZE                    1024      /* 静态栈深 520B，4KB 留 >7 倍余量 */
TaskHandle_t DET_Task_Handler;          
void det_task(void *pvParameters);      

/* GSM线程 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define GSM_TASK_PRIO                   14      
#define GSM_STK_SIZE                    512       /* 静态栈深 600B，2KB 留 >3 倍余量 */
TaskHandle_t GSM_Task_Handler;          
void gsm_task(void *pvParameters);      

/* 打印线程 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define PRINT_TASK_PRIO                 2      
#define PRINT_STK_SIZE                  512    
TaskHandle_t PRINT_Task_Handler;         
void print_task(void *pvParameters);     

/* DTU线程 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define DTU_TASK_PRIO     			       7       
#define DTU_STK_SIZE      			       512       /* 静态栈深 248B，2KB 留 >8 倍余量 */
TaskHandle_t DTU_Task_Handler;     
void dtu_task(void *pvParameters); 

/* SD CARD线程 任务 配置（TF 卡在线检测，优先级最低）
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define SD_TASK_PRIO                   5
#define SD_STK_SIZE                    768        /* 静态栈深 1048B，3KB 留近 3 倍余量 */
TaskHandle_t SD_Task_Handler;
void sd_task(void *pvParameters);

/* 4G 隧道线程 任务 配置（摄像机 Web 页面经 4G 内网穿透, 见 cam_tunnel.c）
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define TUNNEL_TASK_PRIO               4
#define TUNNEL_STK_SIZE                1024
TaskHandle_t TUNNEL_Task_Handler;
void cam_tunnel_task(void *pvParameters);

/******************************************************************************************************/


/*
*********************************************************************************************************
*    函 数 名: start_task_create
*    功能说明: 创建所有的任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void start_task_create(void)
{
    /* start_task任务 */
    xTaskCreate((TaskFunction_t )start_task,
                            (const char *   )"start_task",
                            (uint16_t       )START_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )START_TASK_PRIO,
                            (TaskHandle_t * )&StartTask_Handler);

    vTaskStartScheduler(); /* 开启任务调度 */
}

/*
*********************************************************************************************************
*    函 数 名: start_task
*    功能说明: 
*    形    参: pvParameters : 传入参数(未用到)
*    返 回 值: 无
*********************************************************************************************************
*/
/* 启动耗时打点: 定位"上电到状态灯闪 10s 以上"到底花在哪一步 */
static uint32_t s_boot_t0;
static uint32_t s_boot_last;

static void boot_trace(const char *name)
{
    uint32_t now = HAL_GetTick();
    printf("[BOOT] %-16s %lu ms (+%lu ms)\r\n", name,
           (unsigned long)(now - s_boot_t0), (unsigned long)(now - s_boot_last));
    s_boot_last = now;
}

void start_task(void *pvParameters)
{
    (void)pvParameters;
    int lwip_retry = 0;

    s_boot_t0 = HAL_GetTick();
    s_boot_last = s_boot_t0;

    /* 系统状态灯先闪起来: 原来只在 app_task 里点, 而 app_task 是最后才创建的,
       littlefs/加密/日志/lwIP 初始化在本板上要 10s 以上, 现场看着像没启动 */
    led_control_function(LD_STATE, LD_FLICKER);
    boot_trace("led");

    save_init_function();               // 文件系统挂载，首次或异常时可能格式化(耗时较长)
    FeedFwdgt();
    boot_trace("save_init");
    crypto_init();                      // 平台报文加密：必须在 littlefs 挂载之后读取参数并探测 LKT4305-GM(SPI4)
    FeedFwdgt();
    boot_trace("crypto_init");
#if (configUSE_DRIVER_SELFTEST == 1)
    elock_test();                       // 电磁锁点动自检（1s 脉冲，打印开锁前后反馈）
#endif
    crypto_test();                      // SM4 芯片回环 + Base64 分帧自检
    FeedFwdgt();
    boot_trace("selftest");
    com_recevie_function_init();        // 初始化接收缓冲区
    app_get_storage_param_function();    // 获取本地存储的数据
    FeedFwdgt();
    boot_trace("params");

    log_init_function();                // 日志批次初始化/一致性修复，可能耗时较长
    FeedFwdgt();
    boot_trace("log_init");

    /* 有线网络初始化: 硬件 + lwIP协议栈 */
    if (enet_system_setup() == 0)
    {
        printf("Ethernet hardware init failed, system running in wireless-only mode!\r\n");
    }
    FeedFwdgt();
    boot_trace("enet");

    while (lwip_comm_init() != 0)
    {
        printf("lwIP Init failed!!\n");
        FeedFwdgt();
        if (++lwip_retry >= 5)
        {
            printf("lwIP Init failed after 5 retries, skip ethernet!\r\n");
            break;
        }
        delay_ms(1000);
    }
    boot_trace("lwip");
    printf("run here!!\n");
    FeedFwdgt();  
    bsp_InitFwdgt(FWDGT_PSC_DIV64,1000);    // 系统初始化完成，看门狗收窄回2s
    FeedFwdgt();
    taskENTER_CRITICAL();           /* 进入临界区 */

    /* 初始化发送模块（内部创建消息池、队列和发送任务） */
    send_task_init();

    xTaskCreate((TaskFunction_t )alarm_task,
                            (const char *   )"alarm_task",
                            (uint16_t       )ALARM_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )ALARM_TASK_PRIO,
                            (TaskHandle_t * )&ALARM_Task_Handler);

    xTaskCreate((TaskFunction_t )det_task,
                            (const char *   )"det_task",
                            (uint16_t       )DET_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )DET_TASK_PRIO,
                            (TaskHandle_t * )&DET_Task_Handler);
                            
    xTaskCreate((TaskFunction_t )app_task,
                            (const char *   )"app_task",
                            (uint16_t       )APP_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )APP_TASK_PRIO,
                            (TaskHandle_t * )&APP_Task_Handler);
    
    xTaskCreate((TaskFunction_t )eth_task,
                            (const char *   )"eth_task",
                            (uint16_t       )ETH_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )ETH_TASK_PRIO,
                            (TaskHandle_t * )&ETH_Task_Handler);

    xTaskCreate((TaskFunction_t )gsm_task,
                            (const char *   )"gsm_task",
                            (uint16_t       )GSM_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )GSM_TASK_PRIO,
                            (TaskHandle_t * )&GSM_Task_Handler);

    xTaskCreate((TaskFunction_t )print_task,
                            (const char *   )"print_task",
                            (uint16_t       )PRINT_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )PRINT_TASK_PRIO,
                            (TaskHandle_t * )&PRINT_Task_Handler);

    xTaskCreate((TaskFunction_t )dtu_task,
                            (const char *   )"dtu_task",
                            (uint16_t       )DTU_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )DTU_TASK_PRIO,
                            (TaskHandle_t * )&DTU_Task_Handler);

    xTaskCreate((TaskFunction_t )sd_task,
                            (const char *   )"sd_task",
                            (uint16_t       )SD_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )SD_TASK_PRIO,
                            (TaskHandle_t * )&SD_Task_Handler);

    xTaskCreate((TaskFunction_t )cam_tunnel_task,
                            (const char *   )"cam_tunnel_task",
                            (uint16_t       )TUNNEL_STK_SIZE,
                            (void *         )NULL,
                            (UBaseType_t    )TUNNEL_TASK_PRIO,
                            (TaskHandle_t * )&TUNNEL_Task_Handler);

#if (configUSE_DOOR == 1)
    door_photo_task_create();       /* 箱门开启自动抓拍并上报(复用日志上报通道) */
#endif

//    freertos_demo();        
    FeedFwdgt();  
    boot_trace("tasks");
    printf("Free heap: %d bytes\n", xPortGetFreeHeapSize());            /*打印剩余堆栈大小*/
    taskEXIT_CRITICAL();            /* 退出临界区 */
    vTaskDelete(StartTask_Handler); /* 删除开始任务 */
}

/*
*********************************************************************************************************
*    函 数 名: sd_task
*    功能说明: TF 卡在线检测任务：每 500ms 读一次 CD(PA15)，处理插拔与自动挂载
*    形    参: pvParameters : 传入参数(未用到)
*    返 回 值: 无
*    说    明: 优先级最低；卡识别失败按间隔重试，不会阻塞其它任务
*********************************************************************************************************
*/
void sd_task(void *pvParameters)
{
    (void)pvParameters;

    for(;;) {
        sd_fs_poll();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

/*
*********************************************************************************************************
*    函 数 名: alarm_task
*    功能说明: 故障检测任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_task(void *pvParameters)
{
    (void)pvParameters;
//    while(1){
//        vTaskDelay(500);
//    }
    alarm_task_function();
}

/*
*********************************************************************************************************
*    函 数 名: app_task
*    功能说明: 主任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void app_task(void *pvParameters)
{
    (void)pvParameters;
//    while(1){
//        vTaskDelay(500);
//    }
    app_task_function();
}

/*
*********************************************************************************************************
*    函 数 名: eth_task
*    功能说明: 网口检测任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void eth_task(void *pvParameters)
{
    (void)pvParameters;
//    while(1){
//        vTaskDelay(500);
//    }
    eth_task_function();
}

/*
*********************************************************************************************************
*    函 数 名: det_task
*    功能说明: 检测任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_task(void *pvParameters)
{
    (void)pvParameters;
//    while(1){

//        vTaskDelay(500);
//    }
    det_task_function();
}

/*
*********************************************************************************************************
*    函 数 名: gsm_task
*    功能说明: 无线通信任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void gsm_task(void *pvParameters)
{
    (void)pvParameters;
//    while(1){

//        vTaskDelay(500);
//    }
#if (configUSE_ECM_COMM == 1)
    ecm_comm_task_function();   /* USB ECM 网卡承载 4G 业务(configUSE_ECM_COMM=1) */
#elif (configUSE_ECM_TEST == 1)
    ecm_test_task_function();   /* 仅验证 ECM 配置/拨号, 不运行 AT Socket 业务 */
#else
    gsm_task_function();        /* 原 AT 指令 Socket 业务(gsm.c) */
#endif
}   

/*
*********************************************************************************************************
*    函 数 名: print_task
*    功能说明: 打印任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void print_task(void *pvParameters)
{
    (void)pvParameters;
//    while(1){
//        vTaskDelay(500);
//    }    
    print_task_function();
}   
/*
*********************************************************************************************************
*    函 数 名: dtu_task
*    功能说明: 透传任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void dtu_task(void *pvParameters)
{
    (void)pvParameters;
//    while(1){
//        vTaskDelay(500);
//    }    
    dtu_task_function();
}     
/*
*********************************************************************************************************
*    函 数 名: vAssertCalled
*    功能说明: FreeRTOS 断言回调(configASSERT 失败时调用)
*    形    参: file/line : 断言所在文件与行号
*    返 回 值: 无
*    注    意: 打印当前任务名与剩余堆, 便于定位卡死/内存耗尽; 不在此处死循环
*********************************************************************************************************
*/
void vAssertCalled(const char *file, int line)
{
    const char *task = "pre-sched";

    if(xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED)
    {
        task = pcTaskGetName(NULL);
    }
    printf("Error: %s, %d [task=%s heap=%lu]\r\n", file, line, task,
           (unsigned long)xPortGetFreeHeapSize());
}

/*
*********************************************************************************************************
*    函 数 名: vApplicationStackOverflowHook
*    功能说明: FreeRTOS 栈溢出钩子(configCHECK_FOR_STACK_OVERFLOW=2 时任务切换检查到栈越界即调用)
*    形    参: xTask/pcTaskName : 越界的任务句柄与名字
*    返 回 值: 无
*    注    意: 只打印不死循环; 任务栈向下增长, 越界会踩坏堆里紧挨着的信号量/队列, 必须按任务名
*              加大该任务栈
*********************************************************************************************************
*/
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    printf("Error: stack overflow [task=%s heap=%lu]\r\n", pcTaskName,
           (unsigned long)xPortGetFreeHeapSize());
}

/******************************************  (END OF FILE) **********************************************/
