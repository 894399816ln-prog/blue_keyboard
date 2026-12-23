// mp_ble_port.h —— 与现有 blue_keyboard / BluKeyborg 固件的适配层接口
// 只需实现下面 5 个函数（默认弱实现见 mp_ble_port.cpp），不改动现有代码逻辑。
#ifndef MP_BLE_PORT_H
#define MP_BLE_PORT_H

#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

// 读取 NVS 中已有的 AppKey/mTLS 密钥（约定 32 字节原始二进制，小程序侧输入 64 位 hex）
// 返回 false 表示未配置 -> 退回「无需鉴权」
bool mp_port_app_key(uint8_t* key /*[32]*/, size_t* key_len);

// 去换行口令匹配入口：直接把 "##U:GBK##" / "##K:WINSPACE##" 交给现有命令解析
// 注意现有实现「去换行」后匹配，因此这里不要追加 '\n' / '\r'
bool mp_port_inject_command(const char* tag);

// 复用现有输出引擎 bluekb_type_utf8_with_unicode()；入参为完整的一段 UTF-8（不含 ## 口令）
bool mp_port_type_utf8(const uint8_t* utf8, size_t len);

// Win+空格组合键（GUI=0x08 + Space=0x2C），可映射到现有 HID keyboard report 发送函数
bool mp_port_win_space(void);

// 真随机数（ESP32-S3 上用 esp_random()）
uint32_t mp_port_random(void);

#ifdef __cplusplus
}
#endif
#endif // MP_BLE_PORT_H
