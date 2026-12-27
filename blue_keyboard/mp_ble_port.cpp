// mp_ble_port.cpp —— 适配 blue_keyboard 2.1.0 的真实实现
// 复用现有 unicode_hid_ext.h / RawKeyboard / layout_kb_profiles.h，不复制任何模式逻辑。
#include "mp_ble_port.h"
#include "mp_ble_config.h"
#include "mp_ble_proto.h"

#include <Arduino.h>
#include <string>
#include <cstring>

#include "RawKeyboard.h"
#include "unicode_hid_ext.h"
#include "layout_kb_profiles.h"

// 定义于 blue_keyboard.ino
extern RawKeyboard Keyboard;
extern uint8_t g_appKey[32];
extern char    g_devId[18];
extern uint8_t g_devSecret[32];

extern "C" {

bool mp_port_device_identity(uint8_t id[17], uint8_t secret[32]) {
  if (!id || !secret || !g_devId[0]) return false;
  memcpy(id, g_devId, 17); // 由 settings.h loadOrGenDeviceIdentity() 生成/加载
  memcpy(secret, g_devSecret, 32);
  return true;
}

bool mp_port_app_key(uint8_t* key, size_t* key_len) {
#if MP_BLE_USE_NVS_APPKEY
  if (!key || !key_len) return false;
  memcpy(key, g_devSecret, 32); // 每设备唯一，云端持有同一份用于签票据
  *key_len = 32;
  return true;
#else
  (void)key; (void)key_len;
  return false; // 走 MP_BLE_AUTH_PASSCODE 轻量口令
#endif
}

// 去换行口令匹配：tryHandleModeCommand() 是纯 strcmp，因此这里直接传不带 \r\n 的 tag
bool mp_port_inject_command(const char* tag) {
  if (!tag || !tag[0]) return false;
  if (bluekb_unicode::tryHandleModeCommand(tag)) return true;
  if (strcmp(tag, MP_BLE_WIN_SPACE_TAG) == 0) return mp_port_win_space();
  return false;
}

bool mp_port_type_utf8(const uint8_t* utf8, size_t len) {
  if (!utf8 || !len) return true;
  std::string s(reinterpret_cast<const char*>(utf8), len); // 模板需要 NUL 结尾
  if (s.find('\0') != std::string::npos) return false;
  // 整段恰好是 ##U:xxx## 时，模板内部会调 tryHandleModeCommand() -> saveMode() 写 NVS；
  // 在这里先转成会话级，保证小程序链路不落盘。
  if (mp_port_inject_mode_runtime(s.c_str())) return true;
  bluekb_type_utf8_with_unicode(Keyboard, s.c_str(), [](const char* ascii_part) {
    sendUnicodeAware(Keyboard, ascii_part);
  });
  return true;
}

bool mp_port_win_space(void) {
  // LGUI=0x08 modifier, Spacebar usage=0x2C；sendRaw() 内部已 press + release
  // 注意：Win+Space 只是「循环切到下一个输入法/键盘布局」，Windows 按窗口记忆状态，
  // 固件无法知道当前是否英文，也不保证一次就切到「美式键盘」。
  Keyboard.sendRaw(0x08, 0x2C);
  delay(MP_BLE_IME_SETTLE_MS);
  return true;
}

bool mp_port_shift_toggle(void) {
  // 纯 Shift 点按：切中文 IME 的「简/英」。选中「美式键盘」但右下角仍是「简」时用它。
  // 同样是切换而非设置，若当前已是「英」会被切回「简」，所以只做手动按钮。
  Keyboard.sendRaw(0x02, 0x00); // LShift=0x02，不带任何按键 usage
  delay(MP_BLE_IME_SETTLE_MS);
  return true;
}

bool mp_port_apply_mode_runtime(uint8_t mode, bool safeAscii) {
  BlueKbUnicodeMode um;
  switch (mode) {
    case MP_MODE_GBK:    um = UNICODE_MODE_WIN_GBK; break;
    case MP_MODE_WINDEC: um = UNICODE_MODE_WIN_DEC; break;
    default: return false;
  }
  // config() 首次调用只以只读方式载入 NVS 默认值；下面只覆盖内存态，不落盘
  bluekb_unicode::config().mode = um;
  bluekb_unicode::config().safeAscii = safeAscii;
  return true;
}

bool mp_port_inject_mode_runtime(const char* tag) {
  if (!tag) return false;
  bluekb_unicode::RuntimeConfig& cfg = bluekb_unicode::config();
  if (strcmp(tag, "##U:GBK##") == 0)       { cfg.mode = UNICODE_MODE_WIN_GBK; return true; }
  if (strcmp(tag, "##U:WINDEC##") == 0)    { cfg.mode = UNICODE_MODE_WIN_DEC; return true; }
  if (strcmp(tag, "##U:WINHEX##") == 0)    { cfg.mode = UNICODE_MODE_WIN_HEX; return true; }
  if (strcmp(tag, "##U:LINUX##") == 0)     { cfg.mode = UNICODE_MODE_LINUX;   return true; }
  if (strcmp(tag, "##U:MAC##") == 0)       { cfg.mode = UNICODE_MODE_MACOS;   return true; }
  if (strcmp(tag, "##U:SAFEASCII##") == 0) { cfg.safeAscii = true;            return true; }
  if (strcmp(tag, "##U:RAWASCII##") == 0)  { cfg.safeAscii = false;           return true; }
  return false;
}

bool mp_port_reset_mode_runtime(void) {
  bluekb_unicode::RuntimeConfig& cfg = bluekb_unicode::config();
  Preferences prefs;
  if (!prefs.begin("ukb_cfg", true)) return false;
  const uint8_t m = prefs.getUChar("umode2", static_cast<uint8_t>(UNICODE_MODE_WIN_GBK));
  if (m <= static_cast<uint8_t>(UNICODE_MODE_MACOS)) {
    cfg.mode = static_cast<BlueKbUnicodeMode>(m);
  }
  cfg.safeAscii = prefs.getUChar("safe_asc", 1) != 0;
  prefs.end();
  return true;
}

uint32_t mp_port_random(void) { return esp_random(); }

} // extern "C"
