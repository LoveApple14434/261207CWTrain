/*============================================================================
 *  main.c - CH552G 摩尔斯双桨电键 -> USB HID 键盘
 *----------------------------------------------------------------------------
 *  硬件:
 *    P1.1 = 点桨 (dit)      ---- 电键 KEY1, 另一端接 GND
 *    P3.3 = 划桨 (dah)      ---- 电键 KEY2, 另一端接 GND
 *    P3.6/P3.7 = USB D+/D-   ---- USB 插电脑
 *    P1.0 = 指示 LED (可选, 高电平点亮, 键闭合时亮)
 *
 *  工作原理:
 *    固件内部实现 iambic 自动键 (点/划记忆 + 双桨交替),
 *    把生成的键控时序用 USB HID 键盘的 "回车" 键按下/松开送给 PC。
 *    Lakey (idirect3d/lakey) 的 Manual(手键) 模式默认 CW 键就是 VK_RETURN(13),
 *    因此无需改 Lakey 参数即可直接拍发, 由 Lakey 解析点划、显示并评分。
 *
 *  两个编译期开关:
 *    KEYER_ENABLE = 1  内置自动键, 只发一个 CW 键 (推荐)
 *    KEYER_ENABLE = 0  原始转发: 点/划分别映射两个不同的键 (给支持双键的软件)
 *============================================================================*/
#include "CH552.H"
#include "usb_hid.h"

/*---------------------------------------------------------------------------
 * 配置
 *---------------------------------------------------------------------------*/
#define KEYER_ENABLE    1           /* 1 = 内部自动键, 0 = 原始双键转发      */
#define USE_LED         0           /* 裸片无 LED 时置 0 (P1.0 不输出)        */

/* Lakey 默认 CW 规则: 点 80ms / 划 240ms / 间隔 80ms, 即 15 wpm
 * 这里保持一致, 开箱即用; 改速度时请同步修改 Lakey 的 "滴"声长 */
#define WPM             18          /* 18 wpm => 单位 66ms (点66/划198/间隔66) */
#define UNIT_MS         (UINT16)(1200 / WPM)

/* HID 键码 (USB HID Usage ID, 键盘页 0x07) */
#define HID_KEY_ENTER   0x28        /* Lakey 默认 CW 键 (VK 13)              */
#define HID_KEY_SPACE   0x2C

#if KEYER_ENABLE
  #define HID_KEY_CW    HID_KEY_ENTER
#else
  #define HID_KEY_DOT   HID_KEY_ENTER
  #define HID_KEY_DASH  HID_KEY_SPACE
#endif

/*---------------------------------------------------------------------------
 * 引脚
 *---------------------------------------------------------------------------*/
sbit PAD_DOT  = P1^1;               /* 点桨: 按下 = 低电平 */
sbit PAD_DASH = P3^3;               /* 划桨: 按下 = 低电平 */
sbit LED      = P1^0;

/*---------------------------------------------------------------------------
 * 1ms 时基 (Timer2 自动重装)
 *---------------------------------------------------------------------------*/
#define F_SYS       24000000UL
#define T2_RELOAD   (65536UL - (F_SYS / 12UL / 1000UL))     /* 2MHz: 2000 计数 */

volatile UINT16 g_ms;

void timer2_isr(void) interrupt INT_NO_TMR2 using 3
{
    TF2 = 0;
    g_ms++;
}

/* 原子地读取 1ms 计数 (16 位读取不能被中断打断) */
static UINT16 ms_now(void)
{
    UINT16 v;

    EA = 0;
    v  = g_ms;
    EA = 1;

    return v;
}

/* 简单延时: 用 Timer2 溢出标志轮询, 不依赖中断
 * (调用时 EA 可能还没打开, 不能等 g_ms!) */
static void delay_ms(UINT16 ms)
{
    while (ms--)
    {
        TF2 = 0;
        while (!TF2)
            ;
    }
}

/*---------------------------------------------------------------------------
 * 初始化
 *---------------------------------------------------------------------------*/
static void clock_init(void)
{
    SAFE_MOD  = 0x55;
    SAFE_MOD  = 0xAA;
    CLOCK_CFG = bOSC_EN_INT | 0x06;     /* 内部 24MHz -> Fsys = Fpll/4 */
    SAFE_MOD  = 0x00;
}

static void gpio_init(void)
{
#if USE_LED
    /* P1.0: 推挽输出, 驱动指示 LED */
    P1_MOD_OC &= (UINT8)~0x01;
    P1_DIR_PU |= 0x01;
    LED = 0;
#endif

    /* P1.1 / P3.3: 开漏 + 上拉 = 输入 (电键另一端接 GND) */
    P1_MOD_OC |= 0x02;
    P1_DIR_PU |= 0x02;
    P3_MOD_OC |= 0x08;
    P3_DIR_PU |= 0x08;
}

static void timer2_init(void)
{
    T2CON   = 0x00;                     /* 16 位自动重装定时器, 内部时钟 */
    RCAP2L  = (UINT8)T2_RELOAD;
    RCAP2H  = (UINT8)(T2_RELOAD >> 8);
    TL2     = RCAP2L;
    TH2     = RCAP2H;
    TF2     = 0;
    ET2     = 1;
    TR2     = 1;
}

/*---------------------------------------------------------------------------
 * 电键输入消抖 (每 1ms 采样一次, 连续 3 次相同才认帐)
 *---------------------------------------------------------------------------*/
static UINT8 pad_dot  = 0;
static UINT8 pad_dash = 0;
static UINT8 dot_cnt  = 0;
static UINT8 dash_cnt = 0;

/* 消抖后的“按下沿”标志, 只在本次 1ms 采样有效 */
static UINT8 pad_dot_edge  = 0;
static UINT8 pad_dash_edge = 0;

static void paddles_sample(void)
{
    UINT8 d = PAD_DOT  ? 0 : 1;
    UINT8 s = PAD_DASH ? 0 : 1;
    UINT8 prev;

    pad_dot_edge  = 0;
    pad_dash_edge = 0;

    if (d == pad_dot)
    {
        dot_cnt = 0;
    }
    else if (++dot_cnt >= 3)
    {
        prev    = pad_dot;
        pad_dot = d;
        dot_cnt = 0;
        if (pad_dot && !prev)
            pad_dot_edge = 1;
    }

    if (s == pad_dash)
    {
        dash_cnt = 0;
    }
    else if (++dash_cnt >= 3)
    {
        prev     = pad_dash;
        pad_dash = s;
        dash_cnt = 0;
        if (pad_dash && !prev)
            pad_dash_edge = 1;
    }
}

/*---------------------------------------------------------------------------
 * iambic 自动键状态机:  ON(点1单元/划3单元) -> GAP(1单元) -> ...
 *---------------------------------------------------------------------------*/
#define PH_IDLE     0
#define PH_ON       1
#define PH_GAP      2

static UINT8  g_phase;
static UINT8  g_elem;                   /* 0 = 点, 1 = 划 */
static UINT16 g_phase_start;
static UINT16 g_phase_dur;
static UINT8  g_mem_dot;
static UINT8  g_mem_dash;
static UINT8  g_last_elem;              /* 上次发出的元件, 用于双桨交替 */
static UINT8  key_state;

static void key_out(UINT8 on)
{
    key_state = on;                     /* LED 在主循环里根据 USB 状态统一驱动 */
}

static void keyer_start_element(UINT16 now, UINT8 dot_in, UINT8 dash_in)
{
    UINT8 req_dot  = (dot_in  || g_mem_dot)  ? 1 : 0;
    UINT8 req_dash = (dash_in || g_mem_dash) ? 1 : 0;
    UINT8 elem;

    if (req_dot && req_dash)
    {
        elem = g_last_elem ? 0 : 1;     /* 双桨同时按下 -> 点/划交替 */
    }
    else if (req_dot)
    {
        elem = 0;
    }
    else
    {
        elem = 1;
    }

    /* 只消耗本次用到的记忆, 另一个保留 (mode B: 可先后补发点、划) */
    if (elem == 0)
        g_mem_dot  = 0;
    else
        g_mem_dash = 0;

    g_elem        = elem;
    g_last_elem   = elem;
    g_phase       = PH_ON;
    g_phase_start = now;
    g_phase_dur   = elem ? (UINT16)(3 * UNIT_MS) : UNIT_MS;
    key_out(1);
}

static void keyer_tick(UINT16 now)
{
    UINT8 dot_in  = pad_dot;
    UINT8 dash_in = pad_dash;

    /* mode B 记忆: 元件/间隔期间出现的“按下沿”才记住; 长按靠电平续发,
       这样松手后不会再补发一个元件 */
    if (pad_dot_edge)  g_mem_dot  = 1;
    if (pad_dash_edge) g_mem_dash = 1;

    if (g_phase == PH_IDLE)
    {
        if (dot_in || dash_in || g_mem_dot || g_mem_dash)
        {
            keyer_start_element(now, dot_in, dash_in);
        }
        return;
    }

    if ((UINT16)(now - g_phase_start) < g_phase_dur)
    {
        return;
    }

    if (g_phase == PH_ON)
    {
        key_out(0);                     /* 元件结束, 进入 1 单元间隔 */
        g_phase       = PH_GAP;
        g_phase_start = now;
        g_phase_dur   = UNIT_MS;
    }
    else
    {
        if (dot_in || dash_in || g_mem_dot || g_mem_dash)
        {
            keyer_start_element(now, dot_in, dash_in);
        }
        else
        {
            g_phase = PH_IDLE;
        }
    }
}

/*---------------------------------------------------------------------------
 * main
 *---------------------------------------------------------------------------*/
void main(void)
{
    UINT16 t_last;
    UINT16 now;
    UINT8  want1, want2;
    UINT8  sent1 = 0xFF;                /* 0xFF = 尚未发送过 */
    UINT8  sent2 = 0xFF;

    clock_init();
    gpio_init();
    timer2_init();

    /* 等内部 24MHz 振荡器 / PLL(96MHz) 稳定后再使能 USB,
       USB SIE 需要稳定的 Fpll/2 = 48MHz 时钟 */
    delay_ms(20);

    usb_init();

    t_last = ms_now();

    while (1)
    {
        /* 1ms 节拍: 采样电键 + 推进键盘时序 */
        now = ms_now();
        if (now != t_last)
        {
            t_last = now;
            paddles_sample();

#if KEYER_ENABLE
            keyer_tick(now);
#else
            key_out((pad_dot || pad_dash) ? 1 : 0);
#endif
        }

#if KEYER_ENABLE
        want1 = key_state ? HID_KEY_CW : 0;
        want2 = 0;
#else
        want1 = pad_dot  ? HID_KEY_DOT  : 0;
        want2 = pad_dash ? HID_KEY_DASH : 0;
#endif

        /* USB 未被配置(如重新枚举)时, 强制重发状态 */
        if (!usb_is_configured())
        {
            sent1 = 0xFF;
            sent2 = 0xFF;
#if USE_LED
            LED = ((g_ms >> 8) & 0x01) ? 1 : 0;      /* 未枚举: 约 0.5s 慢闪 */
#endif
        }
#if USE_LED
        else
        {
            LED = key_state;                        /* 已枚举: 跟随键状态  */
        }
#endif

        /* 键状态变化时提交一份新的 HID 报告 */
        if (want1 != sent1 || want2 != sent2)
        {
            if (usb_hid_send(want1, want2))
            {
                sent1 = want1;
                sent2 = want2;
            }
        }
    }
}
