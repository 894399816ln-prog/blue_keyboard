// mp_ble_config.h —— 小程序专用 BLE Service 的编译期配置（已按 blue_keyboard 2.1.0 固件适配）
#ifndef MP_BLE_CONFIG_H
#define MP_BLE_CONFIG_H

#define MP_BLE_ENABLE 1

// NimBLE-Arduino 2.x：回调带 NimBLEConnInfo&（与 blue_keyboard.ino 的 WriteCallback 一致）
#define MP_BLE_NIMBLE_LEGACY_CALLBACKS 0

// ---- 应用层鉴权 ----
#define MP_BLE_AUTH_REQUIRED 1
// 轻量口令模式：固件 NVS 里 AppKey 无法直接在手机上以 hex 查看，联调/日常使用推荐用口令
#define MP_BLE_AUTH_PASSCODE "bkmp-2026" // <=14 字节，改这里也要改小程序输入框
// 置 1 则改用 NVS g_appKey[32] 的 HMAC-SHA256（小程序需输入 64 位十六进制 AppKey）
#define MP_BLE_USE_NVS_APPKEY 0

// 现有 ServerCallbacks::onConnect 会 startSecurity()，导致手机弹系统 PIN。
// 改为延迟发起：若这段时间内小程序已订阅/写入本 Service，则完全跳过配对。
#define MP_BLE_SECURITY_DELAY_MS 2500

// 现有固件首次配对后会 setScanFilter(connect-whitelist-only)，未绑定的手机无法连接。
// 置 1 时把连接过滤放宽为 connect-any，安全性由上面的应用层口令/HMAC 承担。
#define MP_BLE_RELAX_CONNECT_FILTER 1

// MTU 来源：1=ble_gatt_mtu(conn)（NimBLE host C API，推荐）；2=NimBLEServer::getPeerMTU；3=NimBLEDevice::getMTU()
#define MP_BLE_MTU_SOURCE 1

#define MP_BLE_MAX_CONNS 3
#define MP_BLE_MAX_TEXT_BYTES 16384
#define MP_BLE_ASSEMBLY_TIMEOUT_MS 8000
#define MP_BLE_TARGET_CHUNK_MTU 247

// 广播沿用现有固件（flags + 12B manufacturer + scan rsp NUS/name），不覆盖、不超 31B
#define MP_BLE_ADV_COMPANY_ID 0xFFFF
#define MP_BLE_ADV_MAGIC0 'B'
#define MP_BLE_ADV_MAGIC1 'K'
#define MP_BLE_NAME_PREFIX "BKMP-"
#define MP_BLE_WIN_SPACE_TAG "##K:WINSPACE##"

#define MP_BLE_RESTART_ADV_ON_CONNECT 1
// NimBLE-Arduino 2.x 用 setValue()+notify() 广播给所有订阅者，避免 notify(data,len,conn) 的 API 差异
#define MP_BLE_NOTIFY_PER_CONN 0

#endif // MP_BLE_CONFIG_H
