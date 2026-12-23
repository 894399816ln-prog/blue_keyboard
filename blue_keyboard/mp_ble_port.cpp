// mp_ble_port.cpp —— 适配 blue_keyboard 2.1.0 的真实实现
// 复用现有 unicode_hid_ext.h / RawKeyboard / layout_kb_profiles.h，不复制任何模式逻辑。
#include "mp_ble_port.h"
#include "mp_ble_config.h"

#include <Arduino.h>
#include <string>
#include <cstring>

#include "RawKeyboard.h"
#include "unicode_hid_ext.h"
#include "layout_kb_profiles.h"

// 定义于 blue_keyboard.ino
extern RawKeyboard Keyboard;
extern uint8_t g_appKey[32];

extern "C" {

bool mp_port_app_key(uint8_t* key, size_t* key_len) {
#if MP_BLE_USE_NVS_APPKEY
  if (!key || !key_len) return false;
  memcpy(key, g_appKey, 32); // initSettings() 已 loadOrGenAppKeyForMTLS()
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
  bluekb_type_utf8_with_unicode(Keyboard, s.c_str(), [](const char* ascii_part) {
    sendUnicodeAware(Keyboard, ascii_part);
  });
  return true;
}

bool mp_port_win_space(void) {
  // Win+空格切输入法/ENG：LGUI=0x08 modifier, Spacebar usage=0x2C
  // RawKeyboard::sendRaw() 内部已 press + release，无需再发空 report
  Keyboard.sendRaw(0x08, 0x2C);
  delay(50);
  return true;
}

uint32_t mp_port_random(void) { return esp_random(); }

} // extern "C"
