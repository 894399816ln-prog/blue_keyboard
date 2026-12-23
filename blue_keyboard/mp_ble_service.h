// mp_ble_service.h —— 小程序专用 BLE Service（blue_keyboard 集成入口）
//
// 接入点（已改在 blue_keyboard.ino）：
//  setup():  mp_ble_service_init(pServer);   紧随 pServer->setCallbacks()，早于任何 service->start()
//            mp_ble_apply_advertising();    applyAdvertisePolicyOnBoot() 之后
//  ServerCallbacks::onConnect/onDisconnect 转发 conn_handle；startSecurity 改为 mp_ble_defer_security()
//  loop():   mp_ble_service_loop();
//  bleGapEvent 的 ENC_CHANGE / DISCONNECT 过滤策略处调用 mp_ble_relax_scan_filter()
//
// 现有 6E400001 NUS、mTLS、Wi-Fi 配网、NVS/AppKey、广播数据全部保持不变。
#ifndef MP_BLE_SERVICE_H
#define MP_BLE_SERVICE_H

#include <stdint.h>
#include <stdbool.h>
#include "mp_ble_config.h"

#if MP_BLE_NIMBLE_LEGACY_CALLBACKS
#define MP_BLE_CONN_HANDLE(x) ((x)->conn_handle)
#else
#define MP_BLE_CONN_HANDLE(x) ((x).getConnHandle())
#endif

#ifdef __cplusplus
extern "C" {
#endif

// 传 NimBLEServer*（void* 避免 C 侧依赖 NimBLE 类型）；必须在 GATT host sync 之前调用
bool mp_ble_service_init(void* server);

// 不改现有广播数据，只在需要时放宽连接白名单过滤并启动广播
void mp_ble_apply_advertising(void);
void mp_ble_relax_scan_filter(void);

// 延迟发起系统配对；若小程序已在延迟窗口内使用本 Service 则彻底跳过（无 PIN 弹窗）
void mp_ble_defer_security(uint16_t conn_handle);

void mp_ble_service_on_connect(uint16_t conn_handle);
void mp_ble_service_on_disconnect(uint16_t conn_handle);
void mp_ble_service_loop(void);

#ifdef __cplusplus
}
#endif
#endif // MP_BLE_SERVICE_H
