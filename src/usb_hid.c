/*============================================================================
 *  usb_hid.c - CH552 USB 设备 + HID 键盘的最小实现
 *----------------------------------------------------------------------------
 *  端点规划:
 *    EP0 (控制) : 64 字节缓冲区 @ xdata 0x0000
 *    EP1 (IN)   : 8 字节报告  @ xdata 0x0040 (分配 64 字节)
 *  报告格式: 标准 Boot 键盘 8 字节
 *    [0] 修饰键  [1] 保留  [2..7] 同时按下的 6 个键码
 *============================================================================*/
#include "CH552.H"
#include "usb_hid.h"

/*---------------------------------------------------------------------------
 * 端点缓冲区: 必须位于 xdata, 由 USB DMA 直接读写
 *---------------------------------------------------------------------------*/
UINT8X Ep0Buffer[64] _at_ 0x0000;
UINT8X Ep1Buffer[64] _at_ 0x0040;

#define EP0_MAX_PACKET      64
#define HID_REPORT_LEN      8

/*---------------------------------------------------------------------------
 * 描述符
 *---------------------------------------------------------------------------*/
UINT8C DevDesc[] = {
    18,                             /* bLength                */
    0x01,                           /* DEVICE                 */
    0x10, 0x01,                     /* bcdUSB 1.10            */
    0x00,                           /* bDeviceClass           */
    0x00,                           /* bDeviceSubClass        */
    0x00,                           /* bDeviceProtocol        */
    EP0_MAX_PACKET,                 /* bMaxPacketSize0        */
    0x09, 0x12,                     /* idVendor  = 0x1209 (pid.codes 测试用) */
    0x01, 0x00,                     /* idProduct = 0x0001     */
    0x00, 0x01,                     /* bcdDevice 1.00         */
    1,                              /* iManufacturer          */
    2,                              /* iProduct               */
    3,                              /* iSerialNumber          */
    1                               /* bNumConfigurations     */
};

/* 标准 Boot 键盘报告描述符 (无 LED 输出项, 主机不会发 SET_REPORT) */
UINT8C ReportDesc[] = {
    0x05, 0x01,                     /* Usage Page (Generic Desktop)   */
    0x09, 0x06,                     /* Usage (Keyboard)               */
    0xA1, 0x01,                     /* Collection (Application)       */
    0x05, 0x07,                     /*   Usage Page (Keyboard)        */
    0x19, 0xE0,                     /*   Usage Min (224)              */
    0x29, 0xE7,                     /*   Usage Max (231)              */
    0x15, 0x00,                     /*   Logical Min (0)              */
    0x25, 0x01,                     /*   Logical Max (1)              */
    0x75, 0x01,                     /*   Report Size (1)              */
    0x95, 0x08,                     /*   Report Count (8)             */
    0x81, 0x02,                     /*   Input (Data,Var,Abs)         */
    0x95, 0x01,                     /*   Report Count (1)             */
    0x75, 0x08,                     /*   Report Size (8)              */
    0x81, 0x01,                     /*   Input (Constant) 保留字节    */
    0x95, 0x06,                     /*   Report Count (6)             */
    0x75, 0x08,                     /*   Report Size (8)              */
    0x15, 0x00,                     /*   Logical Min (0)              */
    0x25, 0x65,                     /*   Logical Max (101)            */
    0x05, 0x07,                     /*   Usage Page (Keyboard)        */
    0x19, 0x00,                     /*   Usage Min (0)                */
    0x29, 0x65,                     /*   Usage Max (101)              */
    0x81, 0x00,                     /*   Input (Data,Array)           */
    0xC0                            /* End Collection                 */
};

/* 配置 + 接口 + HID + 端点 (34 字节) */
UINT8C CfgDesc[] = {
    /* Configuration */
    9, 0x02,
    34, 0,                          /* wTotalLength = 9+9+9+7        */
    1,                              /* bNumInterfaces            */
    1,                              /* bConfigurationValue       */
    0,                              /* iConfiguration            */
    0x80,                           /* bmAttributes: bus powered */
    50,                             /* bMaxPower = 100mA         */
    /* Interface */
    9, 0x04,
    0,                              /* bInterfaceNumber          */
    0,                              /* bAlternateSetting         */
    1,                              /* bNumEndpoints             */
    0x03,                           /* bInterfaceClass = HID     */
    0x01,                           /* bInterfaceSubClass (boot) */
    0x01,                           /* bInterfaceProtocol (kbd)  */
    0,                              /* iInterface                */
    /* HID */
    9, 0x21,
    0x11, 0x01,                     /* bcdHID 1.11               */
    0,                              /* bCountryCode              */
    1,                              /* bNumDescriptors           */
    0x22,                           /* REPORT                    */
    sizeof(ReportDesc) & 0xFF,
    sizeof(ReportDesc) >> 8,
    /* Endpoint IN 1 */
    7, 0x05,
    0x81,                           /* bEndpointAddress: EP1 IN  */
    0x03,                           /* bmAttributes: interrupt   */
    HID_REPORT_LEN, 0,              /* wMaxPacketSize            */
    1                               /* bInterval = 1ms           */
};

#define CFG_HID_OFFSET      18      /* 配置描述符中 HID 描述符的偏移 */

UINT8C StrLang[]    = { 0x09, 0x04 };                       /* 0x0409 en-US */
UINT8C StrVendor[]  = { 'C', 'H', '5', '5', '2' };
UINT8C StrProduct[] = { 'M', 'o', 'r', 's', 'e', ' ', 'P', 'a', 'd', 'd', 'l', 'e' };
UINT8C StrSerial[]  = { '0', '0', '0', '1' };

/*---------------------------------------------------------------------------
 * 内部状态
 *---------------------------------------------------------------------------*/
static UINT8 usb_cfg_flag = 0;      /* 已被 SetConfiguration */
static UINT8 ep1_free     = 1;      /* EP1 可以提交新报告   */
static UINT8 hid_protocol = 1;      /* 1 = report protocol  */
static UINT8 pending_addr = 0xFF;   /* SET_ADDRESS 待生效地址 */

/*---------------------------------------------------------------------------
 * 小工具
 *---------------------------------------------------------------------------*/
static void ep0_copy(UINT8C *p, UINT8 n)
{
    UINT8 i;
    for (i = 0; i < n; i++)
    {
        Ep0Buffer[i] = p[i];
    }
}

/* 把 ASCII 字符串做成 USB 字符串描述符 (UTF-16LE), 返回长度 */
static UINT8 make_string(UINT8C *p, UINT8 n)
{
    UINT8 i;
    Ep0Buffer[0] = (UINT8)(2 + 2 * n);
    Ep0Buffer[1] = 0x03;
    for (i = 0; i < n; i++)
    {
        Ep0Buffer[2 + 2 * i] = p[i];
        Ep0Buffer[3 + 2 * i] = 0x00;
    }
    return Ep0Buffer[0];
}

/*---------------------------------------------------------------------------
 * 控制传输: SETUP 阶段处理
 *---------------------------------------------------------------------------*/
static void usb_handle_setup(void)
{
    UINT8  bmRequestType = Ep0Buffer[0];
    UINT8  bRequest      = Ep0Buffer[1];
    UINT16 wValue        = (UINT16)Ep0Buffer[2] | ((UINT16)Ep0Buffer[3] << 8);
    UINT16 wLength       = (UINT16)Ep0Buffer[6] | ((UINT16)Ep0Buffer[7] << 8);
    UINT8  len           = 0;
    UINT8  stall         = 0;

    if ((bmRequestType & USB_REQ_TYP_MASK) == USB_REQ_TYP_STANDARD)
    {
        switch (bRequest)
        {
        case USB_GET_DESCRIPTOR:
            switch ((UINT8)(wValue >> 8))
            {
            case 0x01:                              /* Device        */
                len = sizeof(DevDesc);
                ep0_copy(DevDesc, len);
                break;
            case 0x02:                              /* Configuration */
                len = sizeof(CfgDesc);
                ep0_copy(CfgDesc, len);
                break;
            case 0x03:                              /* String        */
                switch ((UINT8)(wValue & 0xFF))
                {
                case 0:
                    Ep0Buffer[0] = 4;
                    Ep0Buffer[1] = 0x03;
                    Ep0Buffer[2] = StrLang[0];
                    Ep0Buffer[3] = StrLang[1];
                    len = 4;
                    break;
                case 1:  len = make_string(StrVendor,  sizeof(StrVendor));  break;
                case 2:  len = make_string(StrProduct, sizeof(StrProduct)); break;
                case 3:  len = make_string(StrSerial,  sizeof(StrSerial));  break;
                default: stall = 1; break;
                }
                break;
            case 0x21:                              /* HID           */
                len = 9;
                ep0_copy(&CfgDesc[CFG_HID_OFFSET], 9);
                break;
            case 0x22:                              /* Report        */
                len = sizeof(ReportDesc);
                ep0_copy(ReportDesc, len);
                break;
            default:
                stall = 1;
                break;
            }
            break;

        case USB_SET_ADDRESS:
            /* 地址要等状态阶段(零长度 IN)发完才生效, 否则状态包会用错地址 */
            pending_addr = (UINT8)(wValue & MASK_USB_ADDR);
            len = 0;
            break;

        case USB_SET_CONFIGURATION:
            usb_cfg_flag = 1;
            ep1_free     = 1;
            len = 0;
            break;

        case USB_GET_CONFIGURATION:
            Ep0Buffer[0] = usb_cfg_flag ? 1 : 0;
            len = 1;
            break;

        case USB_GET_STATUS:
            Ep0Buffer[0] = 0;
            Ep0Buffer[1] = 0;
            len = 2;
            break;

        case USB_GET_INTERFACE:
            Ep0Buffer[0] = 0;
            len = 1;
            break;

        case USB_SET_INTERFACE:
        case USB_CLEAR_FEATURE:
        case USB_SET_FEATURE:
            len = 0;
            break;

        default:
            stall = 1;
            break;
        }
    }
    else if ((bmRequestType & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
    {
        switch (bRequest)
        {
        case HID_SET_IDLE:
            len = 0;
            break;
        case HID_GET_IDLE:
            Ep0Buffer[0] = 0;
            len = 1;
            break;
        case HID_SET_PROTOCOL:
            hid_protocol = (UINT8)wValue;
            len = 0;
            break;
        case HID_GET_PROTOCOL:
            Ep0Buffer[0] = hid_protocol;
            len = 1;
            break;
        case HID_GET_REPORT:
            /* 返回当前"全松开"报告 */
            Ep0Buffer[0] = 0;
            Ep0Buffer[1] = 0;
            Ep0Buffer[2] = 0;
            Ep0Buffer[3] = 0;
            Ep0Buffer[4] = 0;
            Ep0Buffer[5] = 0;
            Ep0Buffer[6] = 0;
            Ep0Buffer[7] = 0;
            len = HID_REPORT_LEN;
            break;
        default:
            stall = 1;
            break;
        }
    }
    else
    {
        stall = 1;
    }

    if (stall)
    {
        UEP0_CTRL = bUEP_R_TOG | bUEP_T_TOG | UEP_R_RES_STALL | UEP_T_RES_STALL;
        return;
    }

    if ((UINT16)len > wLength)
    {
        len = (UINT8)wLength;
    }
    UEP0_T_LEN = len;
    UEP0_CTRL  = bUEP_R_TOG | bUEP_T_TOG | UEP_R_RES_ACK | UEP_T_RES_ACK;
}

/*---------------------------------------------------------------------------
 * USB 中断
 *---------------------------------------------------------------------------*/
void usb_isr(void) interrupt INT_NO_USB using 1
{
    UINT8 token;
    UINT8 ep;

    if (UIF_TRANSFER)
    {
        token = USB_INT_ST & MASK_UIS_TOKEN;
        ep    = USB_INT_ST & MASK_UIS_ENDP;

        if (token == UIS_TOKEN_SETUP)
        {
            usb_handle_setup();
        }
        else if (token == UIS_TOKEN_IN)
        {
            if (ep == 0)
            {
                /* 控制传输的数据/状态阶段已发完:
                   期望主机发 DATA1 的 OUT 状态包 */
                UEP0_T_LEN = 0;
                UEP0_CTRL  = bUEP_R_TOG | bUEP_T_TOG | UEP_R_RES_ACK | UEP_T_RES_NAK;

                if (pending_addr != 0xFF)     /* SET_ADDRESS 状态阶段完成 */
                {
                    USB_DEV_AD  = (USB_DEV_AD & bUDA_GP_BIT) | pending_addr;
                    pending_addr = 0xFF;
                }
            }
            else if (ep == 1)
            {
                /* 报告发送完毕, 释放端点 */
                UEP1_CTRL = (UEP1_CTRL & ~MASK_UEP_T_RES) | UEP_T_RES_NAK;
                ep1_free  = 1;
            }
        }
        else if (token == UIS_TOKEN_OUT)
        {
            if (ep == 0)
            {
                UEP0_CTRL = UEP_R_RES_ACK | UEP_T_RES_NAK;
            }
        }

        UIF_TRANSFER = 0;
    }

    if (UIF_BUS_RST)
    {
        UIF_BUS_RST = 0;
        USB_DEV_AD  = 0x00;
        usb_cfg_flag = 0;
        ep1_free     = 1;
        pending_addr = 0xFF;
        UEP0_T_LEN = 0;
        UEP1_T_LEN = 0;
        UEP0_CTRL = UEP_R_RES_ACK | UEP_T_RES_NAK;
        UEP1_CTRL = (UEP1_CTRL & ~MASK_UEP_T_RES) | UEP_T_RES_NAK;
    }
}

/*---------------------------------------------------------------------------
 * 对外接口
 *---------------------------------------------------------------------------*/
void usb_init(void)
{
    PIN_FUNC |= bUSB_IO_EN;             /* P3.6/P3.7 切换到 USB            */

    USB_CTRL   = 0x00;                  /* 关闭 USB, 开始初始化            */
    UDEV_CTRL  = bUD_PD_DIS;            /* 关闭内部下拉                    */
    USB_DEV_AD = 0x00;

    UEP0_DMA   = 0x0000;                /* 与 Ep0Buffer 地址一致           */
    UEP1_DMA   = 0x0040;                /* 与 Ep1Buffer 地址一致           */

    UEP4_1_MOD = bUEP1_TX_EN;           /* EP1 只用 IN, 64 字节缓冲区      */
    UEP2_3_MOD = 0x00;

    UEP0_CTRL  = UEP_R_RES_ACK | UEP_T_RES_NAK;
    UEP1_CTRL  = bUEP_AUTO_TOG | UEP_T_RES_NAK;
    UEP0_T_LEN = 0;
    UEP1_T_LEN = 0;

    USB_INT_FG = 0x1F;                  /* 写 1 清除所有中断标志       */
    USB_INT_EN = bUIE_TRANSFER | bUIE_BUS_RST;

    USB_CTRL   = bUC_DEV_PU_EN | bUC_INT_BUSY | bUC_DMA_EN;
    UDEV_CTRL |= bUD_PORT_EN;

    /* 注意: IE_USB 是 IE_EX 的位(sbit), 不能用 IE_EX |= IE_USB (那样是空操作) */
    IE_USB = 1;
    EA     = 1;
}

bit usb_is_configured(void)
{
    return (usb_cfg_flag != 0);
}

bit usb_hid_send(UINT8 key1, UINT8 key2)
{
    bit ok = 0;

    if (!usb_cfg_flag)
    {
        return 0;
    }

    EA = 0;
    if (ep1_free)
    {
        ep1_free = 0;
        ok = 1;
    }
    EA = 1;

    if (!ok)
    {
        return 0;
    }

    Ep1Buffer[0] = 0x00;                /* 修饰键                          */
    Ep1Buffer[1] = 0x00;                /* 保留                            */
    Ep1Buffer[2] = key1;
    Ep1Buffer[3] = key2;
    Ep1Buffer[4] = 0x00;
    Ep1Buffer[5] = 0x00;
    Ep1Buffer[6] = 0x00;
    Ep1Buffer[7] = 0x00;

    UEP1_T_LEN = HID_REPORT_LEN;
    UEP1_CTRL  = (UEP1_CTRL & ~MASK_UEP_T_RES) | UEP_T_RES_ACK;
    return 1;
}
