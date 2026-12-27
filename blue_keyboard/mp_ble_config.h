// mp_ble_config.h —— 小程序专用 BLE Service 的编译期配置（已按 blue_keyboard 2.1.0 固件适配）
#ifndef MP_BLE_CONFIG_H
#define MP_BLE_CONFIG_H

#define MP_BLE_ENABLE 1

// 量产/小程序直连模式：首次上电不进 SoftAP 配网页，直接把 setup_done 置 1 并继续初始化 BLE。
// 小程序链路的鉴权只依赖应用层口令/HMAC，不用网页密码(pw_kdf)与系统 PIN；
// BLE 名、AppKey、键盘布局、配对标志均由 initSettings() 自动生成默认値。
// 置 0 可恢复原来的首次 Wi-Fi 配网流程。
#define MP_BLE_SKIP_SETUP_PORTAL 1

// 纯小程序量产模式：彻底关闭系统层配对/绑定，不再弹出无屏设备上看不到的 6 位 PIN。
// RX/TX 特征本就不带 _AUTHEN/_ENCRYPT，链路不加密；安全由应用层口令（后续 dev_secret 票据）承担。
// 置 0 可恢复 BluKeyborg App 的系统配对链路。
#define MP_BLE_DISABLE_SYSTEM_PAIRING 1

// NimBLE-Arduino 2.x：回调带 NimBLEConnInfo&（与 blue_keyboard.ino 的 WriteCallback 一致）
#define MP_BLE_NIMBLE_LEGACY_CALLBACKS 0

// ---- 应用层鉴权 ----
#define MP_BLE_AUTH_REQUIRED 1
// 轻量口令模式：固件 NVS 里 AppKey 无法直接在手机上以 hex 查看，联调/日常使用推荐用口令
#define MP_BLE_AUTH_PASSCODE "bkmp-2026" // <=14 字节，改这里也要改小程序输入框
// 置 1 则改用每设备根密钥 dev_secret 的 HMAC-SHA256（小程序向云函数领短期票据）
// dev_secret 由设备首次上电自生成并存 NVS，统一固件可刷任意多台，不需要产线预置
#define MP_BLE_USE_NVS_APPKEY 1

// 现有 ServerCallbacks::onConnect 会 startSecurity()，导致手机弹系统 PIN。
// 改为延迟发起：若这段时间内小程序已订阅/写入本 Service，则完全跳过配对。
#define MP_BLE_SECURITY_DELAY_MS 2500

// 现有固件首次配对后会 setScanFilter(connect-whitelist-only)，未绑定的手机无法连接。
// 置 1 时把连接过滤放宽为 connect-any，安全性由上面的应用层口令/HMAC 承担。
#define MP_BLE_RELAX_CONNECT_FILTER 1

// MTU 来源：1/2=ble_att_mtu(conn)（NimBLE 2.6.1 host C API，推荐）；3=NimBLEDevice::getMTU() 兜底
#define MP_BLE_MTU_SOURCE 1

#define MP_BLE_MAX_CONNS 3
// 打字开始前给 Windows 留出切输入法/NumLock/焦点窗口生效的时间，消除短文本首字符乱码
#define MP_BLE_TYPE_WARMUP_MS 180
// Win+Space / Shift 点按后等待 Windows 输入法状态真正切换完成
#define MP_BLE_IME_SETTLE_MS 300
// 打字任务按 UTF-8 边界切成小段，段与段之间上报进度并允许 CANCEL
#define MP_BLE_TYPE_SLICE_BYTES 32
#define MP_BLE_MAX_TEXT_BYTES 16384
#define MP_BLE_ASSEMBLY_TIMEOUT_MS 8000
#define MP_BLE_TARGET_CHUNK_MTU 247

// 广播沿用现有固件（flags + 12B manufacturer + scan rsp NUS/name），不覆盖、不超 31B
#define MP_BLE_ADV_COMPANY_ID 0xFFFF
#define MP_BLE_ADV_MAGIC0 'B'
#define MP_BLE_ADV_MAGIC1 'K'
#define MP_BLE_NAME_PREFIX "NWXZS-" // 量产识别前缀；实际固件广播名由 settings.h 的 computeDefaultBleName() 生成
#define MP_BLE_WIN_SPACE_TAG "##K:WINSPACE##"

#define MP_BLE_RESTART_ADV_ON_CONNECT 1
// NimBLE-Arduino 2.x 用 setValue()+notify() 广播给所有订阅者，避免 notify(data,len,conn) 的 API 差异
#define MP_BLE_NOTIFY_PER_CONN 0

#endif // MP_BLE_CONFIG_H
