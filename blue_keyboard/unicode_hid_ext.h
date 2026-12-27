#pragma once

#include <Arduino.h>
#include <USBHIDKeyboard.h>
#include <Preferences.h>
#include <stdint.h>
#include <string.h>
#include <string>

#if __has_include("gbk_table.h")
#include "gbk_table.h"
#define BLUEKB_HAS_GBK_TABLE 1
#else
#define BLUEKB_HAS_GBK_TABLE 0
#endif

// 按键时序 (ms)：适当放宽以确保连续中英混排输入稳定不漏码。
// 短文本首字符丢失多因 Alt 按下后 Windows 尚未处理完 report，或前一个 Alt 码刚提交；
// 这里统一留足建立/提交时间，代价是长文本每字略慢。
#ifndef UNICODE_ALT_HOLD_MS
#define UNICODE_ALT_HOLD_MS     12
#endif
#ifndef UNICODE_DIGIT_DELAY_MS
#define UNICODE_DIGIT_DELAY_MS  8
#endif
#ifndef UNICODE_CHAR_COMMIT_MS
#define UNICODE_CHAR_COMMIT_MS  20
#endif

enum BlueKbUnicodeMode : uint8_t {
    UNICODE_MODE_WIN_GBK = 0, // 默认：Windows 免注册表通用 GBK 十进制（适用于简体中文系统下的浏览器/微信/Win10记事本/VS Code/Excel 等）
    UNICODE_MODE_WIN_DEC = 1, // Windows 富文本模式（Alt + Unicode 十进制，适用于 Word / WordPad / Win11 新版记事本）
    UNICODE_MODE_WIN_HEX = 2, // Windows 十六进制模式（需电脑开启 EnableHexNumpad 注册表）
    UNICODE_MODE_LINUX   = 3, // Linux IBus/GTK 模式 (Ctrl + Shift + U -> Hex -> Enter)
    UNICODE_MODE_MACOS   = 4  // macOS Unicode Hex Input 模式 (Option + Hex)
};

namespace bluekb_unicode {

static constexpr uint8_t MOD_LCTRL        = 0x01;
static constexpr uint8_t MOD_LSHIFT       = 0x02;
static constexpr uint8_t MOD_LALT         = 0x04;

static constexpr uint8_t HID_USAGE_A      = 0x04; // 'a'..'f' -> 0x04..0x09
static constexpr uint8_t HID_USAGE_U      = 0x18; // 'u'
static constexpr uint8_t HID_USAGE_1      = 0x1E; // 顶排 '1'..'9' -> 0x1E..0x26
static constexpr uint8_t HID_USAGE_0      = 0x27; // 顶排 '0'
static constexpr uint8_t HID_USAGE_ENTER  = 0x28; // Enter
static constexpr uint8_t HID_USAGE_KP_ADD = 0x57; // 小键盘 '+'
static constexpr uint8_t HID_USAGE_KP_1   = 0x59; // 小键盘 '1'..'9' -> 0x59..0x61
static constexpr uint8_t HID_USAGE_KP_0   = 0x62; // 小键盘 '0'

struct RuntimeConfig {
    BlueKbUnicodeMode mode;
    bool safeAscii;
    bool loaded;
};

inline RuntimeConfig& config() {
    static RuntimeConfig cfg = { UNICODE_MODE_WIN_GBK, true, false };
    if (!cfg.loaded) {
        Preferences prefs;
        if (prefs.begin("ukb_cfg", true)) {
            uint8_t savedMode = prefs.getUChar("umode2", static_cast<uint8_t>(UNICODE_MODE_WIN_GBK));
            if (savedMode <= static_cast<uint8_t>(UNICODE_MODE_MACOS)) {
                cfg.mode = static_cast<BlueKbUnicodeMode>(savedMode);
            }
            uint8_t savedSafe = prefs.getUChar("safe_asc", 1);
            cfg.safeAscii = (savedSafe != 0);
            prefs.end();
        }
        cfg.loaded = true;
    }
    return cfg;
}

inline void saveMode(BlueKbUnicodeMode new_mode) {
    config().mode = new_mode;
    Preferences prefs;
    if (prefs.begin("ukb_cfg", false)) {
        prefs.putUChar("umode2", static_cast<uint8_t>(new_mode));
        prefs.end();
    }
}

inline void saveSafeAscii(bool enabled) {
    config().safeAscii = enabled;
    Preferences prefs;
    if (prefs.begin("ukb_cfg", false)) {
        prefs.putUChar("safe_asc", enabled ? 1 : 0);
        prefs.end();
    }
}

/**
 * 可随时在手机 BluKeyborg 发送以下口令切换模式（自动断电保存，不改动蓝牙加密协议）：
 *   ##U:GBK##        -> 切回默认 Windows GBK 通用模式（浏览器/微信/Win10记事本/VS Code/Excel）
 *   ##U:WINDEC##     -> 切换为 Windows 富文本 Unicode 十进制模式（Word / Win11新版记事本）
 *   ##U:WINHEX##     -> 切换为 Windows 十六进制模式
 *   ##U:LINUX##      -> 切换为 Linux 模式
 *   ##U:MAC##        -> 切换为 macOS 模式
 *   ##U:SAFEASCII##  -> 开启英文/数字/符号防中文输入法拦截（默认开启）
 *   ##U:RAWASCII##   -> 英文/数字/符号恢复原生按键敲击（适用于不支持 Alt 码的特殊终端或游戏）
 */
inline bool tryHandleModeCommand(const char* s) {
    if (!s) return false;
    if (strcmp(s, "##U:GBK##") == 0)       { saveMode(UNICODE_MODE_WIN_GBK); return true; }
    if (strcmp(s, "##U:WINDEC##") == 0)    { saveMode(UNICODE_MODE_WIN_DEC); return true; }
    if (strcmp(s, "##U:WINHEX##") == 0)    { saveMode(UNICODE_MODE_WIN_HEX); return true; }
    if (strcmp(s, "##U:LINUX##") == 0)     { saveMode(UNICODE_MODE_LINUX);   return true; }
    if (strcmp(s, "##U:MAC##") == 0)       { saveMode(UNICODE_MODE_MACOS);   return true; }
    if (strcmp(s, "##U:SAFEASCII##") == 0) { saveSafeAscii(true);            return true; }
    if (strcmp(s, "##U:RAWASCII##") == 0)  { saveSafeAscii(false);           return true; }
    return false;
}

inline void sendRawReport(USBHIDKeyboard& kbd, uint8_t modifiers, uint8_t key0) {
    KeyReport rpt = {};
    rpt.modifiers = modifiers;
    rpt.keys[0]   = key0;
    kbd.sendReport(&rpt);
}

inline uint8_t digitToNumpadUsage(char digitChar) {
    if (digitChar == '0') return HID_USAGE_KP_0;
    return static_cast<uint8_t>(HID_USAGE_KP_1 + (digitChar - '1'));
}

inline uint8_t nibbleToWinHidUsage(uint8_t nibble) {
    if (nibble == 0) return HID_USAGE_KP_0;
    if (nibble <= 9) return static_cast<uint8_t>(HID_USAGE_KP_1 + (nibble - 1));
    return static_cast<uint8_t>(HID_USAGE_A + (nibble - 10));
}

inline uint8_t nibbleToTopRowHidUsage(uint8_t nibble) {
    if (nibble == 0) return HID_USAGE_0;
    if (nibble <= 9) return static_cast<uint8_t>(HID_USAGE_1 + (nibble - 1));
    return static_cast<uint8_t>(HID_USAGE_A + (nibble - 10));
}

// 纯数字 Left Alt + 小键盘 0..9 序列发送（不触碰任何字母键）
inline void sendAltDecimalString(USBHIDKeyboard& kbd, const char* digits) {
    if (!digits || digits[0] == '\0') return;

    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_ALT_HOLD_MS);

    for (const char* d = digits; *d != '\0'; ++d) {
        if (*d < '0' || *d > '9') continue;
        sendRawReport(kbd, MOD_LALT, digitToNumpadUsage(*d));
        delay(UNICODE_DIGIT_DELAY_MS);
        sendRawReport(kbd, MOD_LALT, 0x00);
        delay(UNICODE_DIGIT_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

// 防中文输入法 ASCII 输出：Alt + 0 + 十进制 ASCII（如 'A' -> Alt+065）
inline void sendSafeAsciiChar(USBHIDKeyboard& kbd, uint8_t ascii_val) {
    char buf[8];
    snprintf(buf, sizeof(buf), "0%u", static_cast<unsigned>(ascii_val));
    sendAltDecimalString(kbd, buf);
}

// Windows GBK 十进制输出（如 '你' -> Alt+50403，'好' -> Alt+47811）
inline void sendWinGbkCodepoint(USBHIDKeyboard& kbd, uint32_t cp) {
    char buf[12];
#if BLUEKB_HAS_GBK_TABLE
    if (cp <= 0xFFFFu) {
        uint16_t gbk = lookupGbkByUnicode(static_cast<uint16_t>(cp));
        if (gbk != 0) {
            if (gbk < 0x0100u) {
                snprintf(buf, sizeof(buf), "0%u", static_cast<unsigned>(gbk));
            } else {
                snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(gbk));
            }
            sendAltDecimalString(kbd, buf);
            return;
        }
    }
#endif
    // 超出 GBK 范围的生僻字或 Emoji 回退为 Unicode 十进制纯数字输入
    snprintf(buf, sizeof(buf), "%lu", static_cast<unsigned long>(cp));
    sendAltDecimalString(kbd, buf);
}

inline void sendWinDecCodepoint(USBHIDKeyboard& kbd, uint32_t cp) {
    char buf[12];
    snprintf(buf, sizeof(buf), "%lu", static_cast<unsigned long>(cp));
    sendAltDecimalString(kbd, buf);
}

inline void sendWinHexUtf16Unit(USBHIDKeyboard& kbd, uint16_t u16) {
    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_ALT_HOLD_MS);

    sendRawReport(kbd, MOD_LALT, HID_USAGE_KP_ADD);
    delay(UNICODE_DIGIT_DELAY_MS);
    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_DIGIT_DELAY_MS);

    for (int shift = 12; shift >= 0; shift -= 4) {
        uint8_t nibble = (u16 >> shift) & 0x0F;
        sendRawReport(kbd, MOD_LALT, nibbleToWinHidUsage(nibble));
        delay(UNICODE_DIGIT_DELAY_MS);
        sendRawReport(kbd, MOD_LALT, 0x00);
        delay(UNICODE_DIGIT_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

inline void sendLinuxCodepoint(USBHIDKeyboard& kbd, uint32_t cp) {
    char hex_buf[10];
    int len = snprintf(hex_buf, sizeof(hex_buf), "%lx", static_cast<unsigned long>(cp));
    if (len <= 0) return;

    sendRawReport(kbd, MOD_LCTRL | MOD_LSHIFT, HID_USAGE_U);
    delay(UNICODE_DIGIT_DELAY_MS);
    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);

    for (int i = 0; i < len; ++i) {
        char c = hex_buf[i];
        uint8_t nibble = (c >= '0' && c <= '9') ? (c - '0') : (10 + (c - 'a'));
        sendRawReport(kbd, 0x00, nibbleToTopRowHidUsage(nibble));
        delay(UNICODE_DIGIT_DELAY_MS);
        sendRawReport(kbd, 0x00, 0x00);
        delay(UNICODE_DIGIT_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, HID_USAGE_ENTER);
    delay(UNICODE_DIGIT_DELAY_MS);
    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

inline void sendMacHexUtf16Unit(USBHIDKeyboard& kbd, uint16_t u16) {
    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_ALT_HOLD_MS);

    for (int shift = 12; shift >= 0; shift -= 4) {
        uint8_t nibble = (u16 >> shift) & 0x0F;
        sendRawReport(kbd, MOD_LALT, nibbleToTopRowHidUsage(nibble));
        delay(UNICODE_DIGIT_DELAY_MS);
        sendRawReport(kbd, MOD_LALT, 0x00);
        delay(UNICODE_DIGIT_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

inline void sendUnicodeCodepoint(USBHIDKeyboard& kbd, uint32_t cp) {
    if (cp == 0xFEFFu) return;        // 跳过 UTF-8 BOM
    if (cp == 0x00A0u) cp = 0x0020u;  // 不换行空格转为普通空格
    if (cp == 0x2212u) cp = 0x002Du;  // 数学减号转为 '-'

    if (cp >= 0x20u && cp <= 0x7Eu) {
        sendSafeAsciiChar(kbd, static_cast<uint8_t>(cp));
        return;
    }

    BlueKbUnicodeMode mode = config().mode;
    if (mode == UNICODE_MODE_WIN_GBK) {
        sendWinGbkCodepoint(kbd, cp);
        return;
    }
    if (mode == UNICODE_MODE_WIN_DEC) {
        sendWinDecCodepoint(kbd, cp);
        return;
    }
    if (mode == UNICODE_MODE_LINUX) {
        sendLinuxCodepoint(kbd, cp);
        return;
    }

    if (cp <= 0xFFFFu) {
        if (mode == UNICODE_MODE_MACOS) {
            sendMacHexUtf16Unit(kbd, static_cast<uint16_t>(cp));
        } else {
            sendWinHexUtf16Unit(kbd, static_cast<uint16_t>(cp));
        }
    } else if (cp <= 0x10FFFFu) {
        uint32_t v = cp - 0x10000u;
        uint16_t high_surrogate = static_cast<uint16_t>(0xD800u + (v >> 10));
        uint16_t low_surrogate  = static_cast<uint16_t>(0xDC00u + (v & 0x3FFu));
        if (mode == UNICODE_MODE_MACOS) {
            sendMacHexUtf16Unit(kbd, high_surrogate);
            sendMacHexUtf16Unit(kbd, low_surrogate);
        } else {
            sendWinHexUtf16Unit(kbd, high_surrogate);
            sendWinHexUtf16Unit(kbd, low_surrogate);
        }
    }
}

inline size_t decodeUtf8One(const char* s, uint32_t& out_cp) {
    const uint8_t b0 = static_cast<uint8_t>(s[0]);
    if (b0 < 0x80u) {
        out_cp = b0;
        return 1;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        const uint8_t b1 = static_cast<uint8_t>(s[1]);
        if ((b1 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (cp >= 0x80u) {
                out_cp = cp;
                return 2;
            }
        }
    } else if ((b0 & 0xF0u) == 0xE0u) {
        const uint8_t b1 = static_cast<uint8_t>(s[1]);
        const uint8_t b2 = static_cast<uint8_t>(s[2]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                          ((uint32_t)(b1 & 0x3Fu) << 6) |
                          (uint32_t)(b2 & 0x3Fu);
            if (cp >= 0x0800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                out_cp = cp;
                return 3;
            }
        }
    } else if ((b0 & 0xF8u) == 0xF0u) {
        const uint8_t b1 = static_cast<uint8_t>(s[1]);
        const uint8_t b2 = static_cast<uint8_t>(s[2]);
        const uint8_t b3 = static_cast<uint8_t>(s[3]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                          ((uint32_t)(b1 & 0x3Fu) << 12) |
                          ((uint32_t)(b2 & 0x3Fu) << 6) |
                          (uint32_t)(b3 & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                out_cp = cp;
                return 4;
            }
        }
    }
    out_cp = b0;
    return 1;
}

inline bool shouldInjectViaAltCode(uint32_t cp) {
    if (cp >= 0x80u) {
        return true;
    }
    BlueKbUnicodeMode mode = config().mode;
    bool isWinAltMode = (mode == UNICODE_MODE_WIN_GBK ||
                         mode == UNICODE_MODE_WIN_DEC ||
                         mode == UNICODE_MODE_WIN_HEX);
    if (isWinAltMode && config().safeAscii && cp >= 0x20u && cp <= 0x7Eu) {
        return true;
    }
    return false;
}

} // namespace bluekb_unicode

template <typename KeyboardT, typename OriginalTyperFn>
inline void bluekb_type_utf8_with_unicode(
    KeyboardT& kbd,
    const char* utf8_str,
    OriginalTyperFn original_typer)
{
    if (!utf8_str || utf8_str[0] == '\0') {
        return;
    }

    if (bluekb_unicode::tryHandleModeCommand(utf8_str)) {
        return;
    }

    // 若本段包含需要小键盘 Alt 码输出的字符，先自动检查并开启电脑端 NumLock
    bool usesAltNumpad = false;
    for (const char* scan = utf8_str; *scan != '\0'; ) {
        uint32_t cp = 0;
        size_t len = bluekb_unicode::decodeUtf8One(scan, cp);
        if (bluekb_unicode::shouldInjectViaAltCode(cp)) {
            usesAltNumpad = true;
            break;
        }
        scan += len;
    }
    if (usesAltNumpad &&
        bluekb_unicode::config().mode != UNICODE_MODE_LINUX &&
        bluekb_unicode::config().mode != UNICODE_MODE_MACOS) {
        kbd.ensureNumLockOn();
    }

    const char* p = utf8_str;
    const char* native_chunk_start = nullptr;

    while (*p != '\0') {
        uint32_t cp = 0;
        size_t char_len = bluekb_unicode::decodeUtf8One(p, cp);

        if (bluekb_unicode::shouldInjectViaAltCode(cp)) {
            if (native_chunk_start != nullptr && p > native_chunk_start) {
                std::string sub(native_chunk_start, static_cast<size_t>(p - native_chunk_start));
                original_typer(sub.c_str());
                native_chunk_start = nullptr;
            }
            bluekb_unicode::sendUnicodeCodepoint(kbd, cp);
        } else {
            if (native_chunk_start == nullptr) {
                native_chunk_start = p;
            }
        }
        p += char_len;
    }

    if (native_chunk_start != nullptr && p > native_chunk_start) {
        std::string sub(native_chunk_start, static_cast<size_t>(p - native_chunk_start));
        original_typer(sub.c_str());
    }
}
