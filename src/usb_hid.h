/*============================================================================
 *  usb_hid.h - CH552 USB HID 键盘 (Boot Protocol) 接口
 *============================================================================*/
#ifndef __USB_HID_H__
#define __USB_HID_H__

#include "CH552.H"

/* 初始化 USB 设备 (需先设置好 24MHz 系统时钟) */
void usb_init(void);

/* 是否已被主机配置 (SetConfiguration 完成) */
bit  usb_is_configured(void);

/* 发送一次 8 字节键盘报告: key1/key2 为 HID 键码, 0 表示无键
 * 返回 1 表示已提交给 USB 端点, 0 表示端点忙或未配置, 需要稍后重试 */
bit  usb_hid_send(UINT8 key1, UINT8 key2);

#endif /* __USB_HID_H__ */
