/*
*********************************************************************************************************
*    函 数 名: OV5640 摄像头驱动模块
*    功能说明: ov5640.c
*    形    参: V1.1
*    返 回 值: 提供 OV5640 初始化、模式切换、图像参数与自动对焦接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，引脚适配雅江通用板(PB9/PD0)，底层改调 bsp_sccb/bsp_dwt
*        V1.1    2026-12-01   zb/zh    ov5640_power_down 改用 if/else，消除 C99 三元表达式 void 分支警告
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./Driver/inc/ov5640.h"
#include "./Driver/inc/ov5640af.h"
#include "./Driver/inc/ov5640cfg.h"
#include "bsp.h"
#include "bsp_core_dwt.h"


/*
**********************************************************************************************************
*    函 数 名: ov5640_read_reg
*    功能说明: OV5640 读寄存器
*    形    参: reg :  寄存器地址
*    返 回 值: 读到的寄存器值
**********************************************************************************************************
*/
uint8_t ov5640_read_reg(uint16_t reg)
{
    uint8_t data = 0;
  
    sccb_start();                       /* 启动SCCB传输 */
    sccb_send_byte(OV5640_ADDR);        /* 写器件ID */
    sccb_send_byte(reg >> 8);           /* 写寄存器高8位地址 */
    sccb_send_byte(reg);                /* 写寄存器低8位地址 */
    sccb_stop();
    
    /* 设置寄存器地址后，才是读 */
    sccb_start();
    sccb_send_byte(OV5640_ADDR | 0X01); /* 发送读命令 */
    data = sccb_read_byte();            /* 读取数据 */
    sccb_nack();
    sccb_stop();
  
    return data;
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_write_reg
*    功能说明: OV5640 写寄存器
*    形    参: reg : 寄存器地址; data: 要写入寄存器的值
*    返 回 值: 0, 成功; 1, 失败;
**********************************************************************************************************
*/
uint8_t ov5640_write_reg(uint16_t reg, uint8_t data)
{
    uint8_t res = 0;
  
    sccb_start();                            /* 启动SCCB传输 */

    if (sccb_send_byte(OV5640_ADDR))res = 1; /* 写器件ID */

    if (sccb_send_byte(reg >> 8))res = 1;    /* 写寄存器高8位地址 */

    if (sccb_send_byte(reg))res = 1;         /* 写寄存器低8位地址 */

    if (sccb_send_byte(data))res = 1;        /* 写数据 */

    sccb_stop();
  
    return res;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_power_down
*    功能说明: 控制 OV5640 电源下拉引脚
*    形    参: enable : 1=进入 POWER DOWN，0=正常供电
*    返 回 值: 无
*********************************************************************************************************
*/
void ov5640_power_down(uint8_t enable)
{
    if (enable)
    {
        OV5640_PWDN(1);
    }
    else
    {
        OV5640_PWDN(0);
    }
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_init
*    功能说明: 初始化 OV5640，校验 ID 并批量写入配置寄存器
*    形    参: 无
*    返 回 值: 0=成功，1=失败
*********************************************************************************************************
*/
uint8_t ov5640_init(void)
{
    uint16_t i = 0;
    uint16_t reg;

    rcu_periph_clock_enable(OV_RESET_GPIO_CLK);     /* 使能OV_RESET脚时钟 */
    rcu_periph_clock_enable(OV_PWDN_GPIO_CLK);      /* 使能OV_PWDN脚时钟 */

    /* OV_RESET引脚模式设置，推挽输出 */
    gpio_mode_set(OV_RESET_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_PULLUP, OV_RESET_GPIO_PIN);
    gpio_output_options_set(OV_RESET_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, OV_RESET_GPIO_PIN);
  
    /* OV_PWDN引脚模式设置，推挽输出 */
    gpio_mode_set(OV_PWDN_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_PULLUP, OV_PWDN_GPIO_PIN);
    gpio_output_options_set(OV_PWDN_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, OV_PWDN_GPIO_PIN);
      
    OV5640_RST(0);      /* 必须先拉低OV5640的RST脚,再上电 */
    dwt_delay_ms(20);    
    OV5640_PWDN(0);     /* POWER ON */    
    dwt_delay_ms(5);
    OV5640_RST(1);      /* 结束复位 */
    dwt_delay_ms(20);
  
    bsp_InitSCCB();     /* 初始化SCCB 的IO口 */
    dwt_delay_ms(5);    
    reg = ov5640_read_reg(OV5640_CHIPIDH);  /* 读取ID 高八位 */
    reg <<= 8;
    reg |= ov5640_read_reg(OV5640_CHIPIDL); /* 读取ID 低八位 */

    if (reg != OV5640_ID)   /* ID是否正常? */
    {
        printf("ID:%d\r\n", reg);
        return 1;           /* 失败 */
    }

    ov5640_write_reg(0x3103, 0X11); /* system clock from pad, bit[1] */
    ov5640_write_reg(0X3008, 0X82); /* 软复位 */
    dwt_delay_ms(10);

    /* 初始化 OV5640 */
    for (i = 0; i < sizeof(ov5640_init_reg_tbl) / 4; i++)
    {
        ov5640_write_reg(ov5640_init_reg_tbl[i][0], ov5640_init_reg_tbl[i][1]);
    }

    return 0;               /* OV5640初始化完成 */
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_jpeg_mode
*    功能说明: OV5640 切换为JPEG模式
*    形    参: 无
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_jpeg_mode(void)
{
    uint16_t i = 0;

    /* 设置:输出JPEG数据 */
    for (i = 0; i < (sizeof(OV5640_jpeg_reg_tbl) / 4); i++)
    {
        ov5640_write_reg(OV5640_jpeg_reg_tbl[i][0], OV5640_jpeg_reg_tbl[i][1]); /* 发送配置数组 */
    }
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_rgb565_mode
*    功能说明: OV5640 切换为RGB565模式
*    形    参: 无
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_rgb565_mode(void)
{
    uint16_t i = 0;

    /* 设置:RGB565输出 */
    for (i = 0; i < (sizeof(ov5640_rgb565_reg_tbl) / 4); i++)
    {
        ov5640_write_reg(ov5640_rgb565_reg_tbl[i][0], ov5640_rgb565_reg_tbl[i][1]); /* 发送配置数组 */
    }
    
    if (0)
    {
//        ov5640_write_reg(0X3821, 0X06);             /* RGB屏,水平镜像 */
    }
}

/* EV曝光补偿设置参数表，支持7个等级 */
const static uint8_t OV5640_EXPOSURE_TBL[7][6] =
{
    0x10, 0x08, 0x10, 0x08, 0x20, 0x10, /* -3 */
    0x20, 0x18, 0x41, 0x20, 0x18, 0x10, /* - */
    0x30, 0x28, 0x61, 0x30, 0x28, 0x10, /* -1 */
    0x38, 0x30, 0x61, 0x38, 0x30, 0x10, /* 0 */
    0x40, 0x38, 0x71, 0x40, 0x38, 0x10, /* +1 */
    0x50, 0x48, 0x90, 0x50, 0x48, 0x20, /* +2 */
    0x60, 0x58, 0xa0, 0x60, 0x58, 0x20, /* +3 */
};

/*
**********************************************************************************************************
*    函 数 名: ov5640_exposure
*    功能说明: OV5640 EV曝光补偿
*    形    参: exposure : 0~6, 代表补偿 -3 ~ 3.
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_exposure(uint8_t exposure)
{
    ov5640_write_reg(0x3212, 0x03);     /* start group 3 */
    ov5640_write_reg(0x3a0f, OV5640_EXPOSURE_TBL[exposure][0]);
    ov5640_write_reg(0x3a10, OV5640_EXPOSURE_TBL[exposure][1]);
    ov5640_write_reg(0x3a1b, OV5640_EXPOSURE_TBL[exposure][2]);
    ov5640_write_reg(0x3a1e, OV5640_EXPOSURE_TBL[exposure][3]);
    ov5640_write_reg(0x3a11, OV5640_EXPOSURE_TBL[exposure][4]);
    ov5640_write_reg(0x3a1f, OV5640_EXPOSURE_TBL[exposure][5]);
    ov5640_write_reg(0x3212, 0x13);     /* end group 3 */
    ov5640_write_reg(0x3212, 0xa3);     /* launch group 3 */
}

/* 灯光模式参数表,支持5个模式 */
const static uint8_t OV5640_WHITEBALANCE_TBL[5][7] =
{
    0x04, 0X00, 0X04, 0X00, 0X04, 0X00, 0X00,   /* Auto,自动 */
    0x06, 0X1C, 0X04, 0X00, 0X04, 0XF3, 0X01,   /* Sunny,日光 */
    0x05, 0X48, 0X04, 0X00, 0X07, 0XCF, 0X01,   /* Office,办公室 */
    0x06, 0X48, 0X04, 0X00, 0X04, 0XD3, 0X01,   /* Cloudy,阴天 */
    0x04, 0X10, 0X04, 0X00, 0X08, 0X40, 0X01,   /* Home,室内 */
};

/*
**********************************************************************************************************
*    函 数 名: ov5640_light_mode
*    功能说明: OV5640 白平衡设置
*    形    参: mode : 0~4, 白平衡模式; 0: 自动   auto; 1: 日光   sunny; 2: 办公室 office; 3: 阴天   cloudy; 4: 家里   home
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_light_mode(uint8_t mode)
{
    uint8_t i;
    ov5640_write_reg(0x3212, 0x03);     /* start group 3 */

    for (i = 0; i < 7; i++)
    {
        ov5640_write_reg(0x3400 + i, OV5640_WHITEBALANCE_TBL[mode][i]); /* 设置白平衡 */
    }
    ov5640_write_reg(0x3212, 0x13);     /* end group 3 */
    ov5640_write_reg(0x3212, 0xa3);     /* launch group 3 */
}

/* 色彩饱和度设置参数表,支持7个等级 */
const static uint8_t OV5640_SATURATION_TBL[7][6] =
{
    0X0C, 0x30, 0X3D, 0X3E, 0X3D, 0X01, /* -3 */
    0X10, 0x3D, 0X4D, 0X4E, 0X4D, 0X01, /* -2 */
    0X15, 0x52, 0X66, 0X68, 0X66, 0X02, /* -1 */
    0X1A, 0x66, 0X80, 0X82, 0X80, 0X02, /* +0 */
    0X1F, 0x7A, 0X9A, 0X9C, 0X9A, 0X02, /* +1 */
    0X24, 0x8F, 0XB3, 0XB6, 0XB3, 0X03, /* +2 */
    0X2B, 0xAB, 0XD6, 0XDA, 0XD6, 0X04, /* +3 */
};

/*
**********************************************************************************************************
*    函 数 名: ov5640_color_saturation
*    功能说明: OV5640 色彩饱和度设置
*    形    参: set : 0~6, 代表色彩饱和度 -3 ~ 3.
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_color_saturation(uint8_t sat)
{
    uint8_t i;
    ov5640_write_reg(0x3212, 0x03);     /* start group 3 */
    ov5640_write_reg(0x5381, 0x1c);
    ov5640_write_reg(0x5382, 0x5a);
    ov5640_write_reg(0x5383, 0x06);

    for (i = 0; i < 6; i++)
    {
        ov5640_write_reg(0x5384 + i, OV5640_SATURATION_TBL[sat][i]);    /* 设置饱和度 */
    }
    
    ov5640_write_reg(0x538b, 0x98);
    ov5640_write_reg(0x538a, 0x01);
    ov5640_write_reg(0x3212, 0x13);     /* end group 3 */
    ov5640_write_reg(0x3212, 0xa3);     /* launch group 3 */
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_brightness
*    功能说明: OV5640 亮度设置
*    形    参: bright : 0~8, 代表亮度 -4 ~ 4.
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_brightness(uint8_t bright)
{
    uint8_t brtval;

    if (bright < 4)brtval = 4 - bright;
    else brtval = bright - 4;

    ov5640_write_reg(0x3212, 0x03);	/* start group 3 */
    ov5640_write_reg(0x5587, brtval << 4);

    if (bright < 4)ov5640_write_reg(0x5588, 0x09);
    else ov5640_write_reg(0x5588, 0x01);

    ov5640_write_reg(0x3212, 0x13); /* end group 3 */
    ov5640_write_reg(0x3212, 0xa3); /* launch group 3 */
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_contrast
*    功能说明: OV5640 对比度设置
*    形    参: contrast : 0~6, 代表对比度 -3 ~ 3.
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_contrast(uint8_t contrast)
{
    uint8_t reg0val = 0X00;     /* contrast = 3, 默认对比度 */
    uint8_t reg1val = 0X20;

    switch (contrast)
    {
        case 0: /* -3 */
            reg1val = reg0val = 0X14;
            break;

        case 1: /* -2 */
            reg1val = reg0val = 0X18;
            break;

        case 2: /* -1 */
            reg1val = reg0val = 0X1C;
            break;

        case 4: /* 1 */
            reg0val = 0X10;
            reg1val = 0X24;
            break;

        case 5: /* 2 */
            reg0val = 0X18;
            reg1val = 0X28;
            break;

        case 6: /* 3 */
            reg0val = 0X1C;
            reg1val = 0X2C;
            break;
    }

    ov5640_write_reg(0x3212, 0x03); /* start group 3 */
    ov5640_write_reg(0x5585, reg0val);
    ov5640_write_reg(0x5586, reg1val);
    ov5640_write_reg(0x3212, 0x13); /* end group 3 */
    ov5640_write_reg(0x3212, 0xa3); /* launch group 3 */
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_sharpness
*    功能说明: OV5640 锐度设置
*    形    参: sharp : 0~33.; 0   : 关闭; 1~32: 锐度范围; 33  : auto
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_sharpness(uint8_t sharp)
{
    if (sharp < 33) /* 设置锐度值 */
    {
        ov5640_write_reg(0x5308, 0x65);
        ov5640_write_reg(0x5302, sharp);
    }
    else    /* 自动锐度 */
    {
        ov5640_write_reg(0x5308, 0x25);
        ov5640_write_reg(0x5300, 0x08);
        ov5640_write_reg(0x5301, 0x30);
        ov5640_write_reg(0x5302, 0x10);
        ov5640_write_reg(0x5303, 0x00);
        ov5640_write_reg(0x5309, 0x08);
        ov5640_write_reg(0x530a, 0x30);
        ov5640_write_reg(0x530b, 0x04);
        ov5640_write_reg(0x530c, 0x06);
    }
}

/* 特效设置参数表,支持7个特效 */
const static uint8_t OV5640_EFFECTS_TBL[7][3] =
{
    0X06, 0x40, 0X10, /* 正常 */
    0X1E, 0xA0, 0X40, /* 冷色 */
    0X1E, 0x80, 0XC0, /* 暖色 */
    0X1E, 0x80, 0X80, /* 黑白 */
    0X1E, 0x40, 0XA0, /* 泛黄 */
    0X40, 0x40, 0X10, /* 反色 */
    0X1E, 0x60, 0X60, /* 偏绿 */
};

/*
**********************************************************************************************************
*    函 数 名: ov5640_special_effects
*    功能说明: OV5640 特效设置
*    形    参: eft : 0~6, 特效效果; 0: 正常; 1: 冷色; 2: 暖色; 3: 黑白; 4: 偏黄; 5: 反色; 6: 偏绿
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_special_effects(uint8_t eft)
{
    ov5640_write_reg(0x3212, 0x03); /* start group 3 */
    ov5640_write_reg(0x5580, OV5640_EFFECTS_TBL[eft][0]);
    ov5640_write_reg(0x5583, OV5640_EFFECTS_TBL[eft][1]); /*  sat U */
    ov5640_write_reg(0x5584, OV5640_EFFECTS_TBL[eft][2]); /*  sat V */
    ov5640_write_reg(0x5003, 0x08);
    ov5640_write_reg(0x3212, 0x13); /* end group 3 */
    ov5640_write_reg(0x3212, 0xa3); /* launch group 3 */
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_test_pattern
*    功能说明: OV5640 测试序列
*    形    参: mode : 0~2; 0: 关闭; 1: 彩条; 2: 色块
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_test_pattern(uint8_t mode)
{
    if (mode == 0)      /* 关闭测试序列 */
    {
        ov5640_write_reg(0X503D, 0X00);
    }
    else if (mode == 1) /* 彩条测试 */
    {
        ov5640_write_reg(0X503D, 0X80);
    }
    else if (mode == 2) /* 色块测试 */
    {
        ov5640_write_reg(0X503D, 0X82);
    }
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_flash_ctrl
*    功能说明: OV5640 闪光灯控制(无效，通过IO口控制)
*    形    参: sw : 闪光灯状态; 0: 关闭; 1: 打开
*    返 回 值: 无
**********************************************************************************************************
*/
void ov5640_flash_ctrl(uint8_t sw)
{
    ov5640_write_reg(0x3016, 0X02);
    ov5640_write_reg(0x301C, 0X02);

    if (sw) /* 打开 */
    {
        ov5640_write_reg(0X3019, 0X02);
    }
    else    /* 关闭 */
    {
        ov5640_write_reg(0X3019, 0X00);
    }
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_outsize_set
*    功能说明: 设置图像输出大小
*    形    参: offx,offy    : 输出图像在ov5640_image_window_set设定窗口(假设长宽为xsize和ysize)上的偏移; width,height : 实际输出图像的宽度和高度
*    返 回 值: 0, 成功; 其他, 失败;
*    说    明: OV5640输出图像的大小(分辨率),完全由该函数确定
**********************************************************************************************************
*/
uint8_t ov5640_outsize_set(uint16_t offx, uint16_t offy, uint16_t width, uint16_t height)
{
    ov5640_write_reg(0X3212, 0X03);         /* 开始组3 */
    
    /* 以下设置决定实际输出尺寸(带缩放) */
    ov5640_write_reg(0x3808, width >> 8);   /* 设置实际输出宽度高字节 */
    ov5640_write_reg(0x3809, width & 0xff); /* 设置实际输出宽度低字节 */
    ov5640_write_reg(0x380a, height >> 8);  /* 设置实际输出高度高字节 */
    ov5640_write_reg(0x380b, height & 0xff);/* 设置实际输出高度低字节 */
    
    /* 以下设置决定输出尺寸在ISP上面的取图范围
     * 范围: xsize-2*offx,ysize-2*offy
     */
    ov5640_write_reg(0x3810, offx >> 8);    /* 设置X offset高字节 */
    ov5640_write_reg(0x3811, offx & 0xff);  /* 设置X offset低字节 */

    ov5640_write_reg(0x3812, offy >> 8);    /* 设置Y offset高字节 */
    ov5640_write_reg(0x3813, offy & 0xff);  /* 设置Y offset低字节 */

    ov5640_write_reg(0X3212, 0X13);         /* 结束组3 */
    ov5640_write_reg(0X3212, 0Xa3);         /* 启用组3设置 */
  
    return 0;
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_image_window_set
*    功能说明: 设置图像开窗大小(ISP大小),非必要,一般无需调用此函数
*    形    参: offx,offy    : 图像在传感器上面的坐标偏移值; width,height : 宽度(对应:horizontal)和高度(对应:vertical)
*    返 回 值: 0, 成功; 其他, 失败;
*    说    明: 在整个传感器上面开窗(最大2592*1944),用于ov5640_outsize_set的输出
**********************************************************************************************************
*/
uint8_t ov5640_image_window_set(uint16_t offx, uint16_t offy, uint16_t width, uint16_t height)
{
    uint16_t xst, yst, xend, yend;
  
    xst = offx;
    yst = offy;
    xend = offx + width - 1;
    yend = offy + height - 1;
    ov5640_write_reg(0X3212, 0X03);     /* 开始组3 */
    ov5640_write_reg(0X3800, xst >> 8);
    ov5640_write_reg(0X3801, xst & 0XFF);
    ov5640_write_reg(0X3802, yst >> 8);
    ov5640_write_reg(0X3803, yst & 0XFF);
    ov5640_write_reg(0X3804, xend >> 8);
    ov5640_write_reg(0X3805, xend & 0XFF);
    ov5640_write_reg(0X3806, yend >> 8);
    ov5640_write_reg(0X3807, yend & 0XFF);
    ov5640_write_reg(0X3212, 0X13);     /* 结束组3 */
    ov5640_write_reg(0X3212, 0Xa3);     /* 启用组3设置 */
  
    return 0;
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_focus_init
*    功能说明: OV5640 初始化自动对焦
*    形    参: 无
*    返 回 值: 0, 成功; 1, 失败;
**********************************************************************************************************
*/
uint8_t ov5640_focus_init(void)
{
    uint16_t i;
    uint16_t addr = 0x8000;
    uint8_t state = 0x8F;
    ov5640_write_reg(0x3000, 0x20); /* reset MCU */

    for (i = 0; i < sizeof(OV5640_AF_Config); i++)
    {
        ov5640_write_reg(addr, OV5640_AF_Config[i]);    /* 发送配置数组 */
        addr++;
    }

    ov5640_write_reg(0x3022, 0x00);
    ov5640_write_reg(0x3023, 0x00);
    ov5640_write_reg(0x3024, 0x00);
    ov5640_write_reg(0x3025, 0x00);
    ov5640_write_reg(0x3026, 0x00);
    ov5640_write_reg(0x3027, 0x00);
    ov5640_write_reg(0x3028, 0x00);
    ov5640_write_reg(0x3029, 0x7f);
    ov5640_write_reg(0x3000, 0x00);
    i = 0;

    do
    {
        state = ov5640_read_reg(0x3029);
        dwt_delay_ms(5);
        i++;

        if (i > 1000)return 1;
    } while (state != 0x70);

    return 0;
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_focus_single
*    功能说明: OV5640 执行一次自动对焦
*    形    参: 无
*    返 回 值: 0, 成功; 1, 失败;
**********************************************************************************************************
*/
uint8_t ov5640_focus_single(void)
{
    uint8_t temp;
    uint16_t retry = 0;
    ov5640_write_reg(0x3022, 0x03); /* 触发一次自动对焦 */

    while (1)
    {
        retry++;
        temp = ov5640_read_reg(0x3029); /* 检查对焦完成状态 */

        if (temp == 0x10)break; /*  focus completed */

        dwt_delay_ms(5);

        if (retry > 1000)return 1;
    }

    return 0;
}

/*
**********************************************************************************************************
*    函 数 名: ov5640_focus_constant
*    功能说明: OV5640 持续自动对焦,当失焦后,会自动继续对焦
*    形    参: 无
*    返 回 值: 0, 成功; 1, 失败;
**********************************************************************************************************
*/
uint8_t ov5640_focus_constant(void)
{
    uint8_t temp = 0;
    uint16_t retry = 0;
    ov5640_write_reg(0x3023, 0x01);
    ov5640_write_reg(0x3022, 0x08); /* 发送IDLE指令 */

    do
    {
        temp = ov5640_read_reg(0x3023);
        retry++;

        if (retry > 1000)return 2;

        dwt_delay_ms(5);
    } while (temp != 0x00);

    ov5640_write_reg(0x3023, 0x01);
    ov5640_write_reg(0x3022, 0x04); /* 发送持续对焦指令 */
    retry = 0;

    do
    {
        temp = ov5640_read_reg(0x3023);
        retry++;

        if (retry > 1000)return 2;

        dwt_delay_ms(5);
    } while (temp != 0x00);         /* 0, 对焦完成; 1, 正在对焦; */

    return 0;
}






