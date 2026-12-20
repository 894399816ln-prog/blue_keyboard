#pragma once

#include <Arduino.h>
#include <USBHIDKeyboard.h>
#include <Preferences.h>
#include <stdint.h>
#include <string.h>
#include <string>

/**
 * 若设为 0（默认）：所有非 ASCII 字符 (>= 0x80，含中文汉字、全角标点、“”‘’—…¥ 等) 均走 Unicode 注入，
 *                   最适合电脑端固定为英文键盘 (en-US) 的场景。
 * 若设为 1：保留 U+0080..U+024F 及 € (U+20AC) 交给原固件的 DE/FR/ES 等欧洲键盘布局表处理，其余走 Unicode。
 */
#ifndef BLUEKB_KEEP_LATIN_LAYOUT_CHARS
#define BLUEKB_KEEP_LATIN_LAYOUT_CHARS 0
#endif

// 单次按键保持与间隔时间 (ms)，兼顾 Windows 输入稳定性与打字速度
#ifndef UNICODE_KEY_DELAY_MS
#define UNICODE_KEY_DELAY_MS    8
#endif
#ifndef UNICODE_CHAR_COMMIT_MS
#define UNICODE_CHAR_COMMIT_MS  14
#endif

enum BlueKbUnicodeMode : uint8_t {
    UNICODE_MODE_WIN_HEX = 0, // 默认：Windows 通用模式 (Alt + KP_PLUS + Hex，需开启 EnableHexNumpad)
    UNICODE_MODE_WIN_DEC = 1, // Windows 免注册表 RichEdit 模式 (Alt + 小键盘十进制，适用于 Word/WordPad 等)
    UNICODE_MODE_LINUX   = 2, // Linux IBus/GTK 模式 (Ctrl + Shift + U -> Hex -> Enter)
    UNICODE_MODE_MACOS   = 3  // macOS Unicode Hex Input 模式 (Option + Hex)
};

namespace bluekb_unicode {

// USB HID Usage Page 0x07 原始键码定义
static constexpr uint8_t MOD_LCTRL       = 0x01;
static constexpr uint8_t MOD_LSHIFT      = 0x02;
static constexpr uint8_t MOD_LALT        = 0x04;

static constexpr uint8_t HID_USAGE_A     = 0x04; // 'a'..'f' -> 0x04..0x09
static constexpr uint8_t HID_USAGE_U     = 0x18; // 'u'
static constexpr uint8_t HID_USAGE_1     = 0x1E; // 顶排 '1'..'9' -> 0x1E..0x26
static constexpr uint8_t HID_USAGE_0     = 0x27; // 顶排 '0'
static constexpr uint8_t HID_USAGE_ENTER = 0x28; // Enter
static constexpr uint8_t HID_USAGE_KP_ADD = 0x57; // 小键盘 '+'
static constexpr uint8_t HID_USAGE_KP_1  = 0x59; // 小键盘 '1'..'9' -> 0x59..0x61
static constexpr uint8_t HID_USAGE_KP_0  = 0x62; // 小键盘 '0'

inline BlueKbUnicodeMode& currentMode() {
    static BlueKbUnicodeMode mode = UNICODE_MODE_WIN_HEX;
    static bool loaded = false;
    if (!loaded) {
        Preferences prefs;
        if (prefs.begin("ukb_cfg", true)) {
            uint8_t saved = prefs.getUChar("umode", UNICODE_MODE_WIN_HEX);
            if (saved <= UNICODE_MODE_MACOS) {
                mode = static_cast<BlueKbUnicodeMode>(saved);
            }
            prefs.end();
        }
        loaded = true;
    }
    return mode;
}

inline void saveMode(BlueKbUnicodeMode new_mode) {
    currentMode() = new_mode;
    Preferences prefs;
    if (prefs.begin("ukb_cfg", false)) {
        prefs.putUChar("umode", static_cast<uint8_t>(new_mode));
        prefs.end();
    }
}

/**
 * 支持在 BluKeyborg 发送框直接发送特殊切换口令（不修改原有 BLE/mTLS 协议）：
 *   ##U:WINHEX##  -> 切换为 Windows 十六进制通用模式（默认）
 *   ##U:WINDEC##  -> 切换为 Windows 十进制小键盘模式
 *   ##U:LINUX##   -> 切换为 Linux Ctrl+Shift+U 模式
 *   ##U:MAC##     -> 切换为 macOS Unicode Hex 模式
 */
inline bool tryHandleModeCommand(const char* s) {
    if (!s) return false;
    if (strcmp(s, "##U:WINHEX##") == 0) { saveMode(UNICODE_MODE_WIN_HEX); return true; }
    if (strcmp(s, "##U:WINDEC##") == 0) { saveMode(UNICODE_MODE_WIN_DEC); return true; }
    if (strcmp(s, "##U:LINUX##")  == 0) { saveMode(UNICODE_MODE_LINUX);   return true; }
    if (strcmp(s, "##U:MAC##")    == 0) { saveMode(UNICODE_MODE_MACOS);   return true; }
    return false;
}

inline void sendRawReport(USBHIDKeyboard& kbd, uint8_t modifiers, uint8_t key0) {
    KeyReport rpt;
    memset(&rpt, 0, sizeof(rpt));
    rpt.modifiers = modifiers;
    rpt.keys[0]   = key0;
    kbd.sendReport(&rpt);
}

// Windows 小键盘模式：0-9 用小键盘键码，a-f 用主键区字母键码
inline uint8_t nibbleToWinHidUsage(uint8_t nibble) {
    if (nibble == 0) return HID_USAGE_KP_0;
    if (nibble <= 9) return static_cast<uint8_t>(HID_USAGE_KP_1 + (nibble - 1));
    return static_cast<uint8_t>(HID_USAGE_A + (nibble - 10));
}

// 主键区十六进制键码（Linux / macOS 使用，不依赖 NumLock）
inline uint8_t nibbleToTopRowHidUsage(uint8_t nibble) {
    if (nibble == 0) return HID_USAGE_0;
    if (nibble <= 9) return static_cast<uint8_t>(HID_USAGE_1 + (nibble - 1));
    return static_cast<uint8_t>(HID_USAGE_A + (nibble - 10));
}

// Windows: Left Alt 按住 -> 小键盘 '+' -> 4 位十六进制 UTF-16 单元 -> 释放 Left Alt
inline void sendWinHexUtf16Unit(USBHIDKeyboard& kbd, uint16_t u16) {
    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_KEY_DELAY_MS);

    sendRawReport(kbd, MOD_LALT, HID_USAGE_KP_ADD);
    delay(UNICODE_KEY_DELAY_MS);
    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_KEY_DELAY_MS);

    for (int shift = 12; shift >= 0; shift -= 4) {
        uint8_t nibble = (u16 >> shift) & 0x0F;
        sendRawReport(kbd, MOD_LALT, nibbleToWinHidUsage(nibble));
        delay(UNICODE_KEY_DELAY_MS);
        // 必须在保持 Alt 按住的前提下释放当前数字键，否则连续相同十六进制位（如 U+4E00“一”）会漏键
        sendRawReport(kbd, MOD_LALT, 0x00);
        delay(UNICODE_KEY_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

// Windows 十进制模式：Left Alt 按住 -> 小键盘十进制数字 -> 释放 Left Alt
inline void sendWinDecCodepoint(USBHIDKeyboard& kbd, uint32_t cp) {
    char dec_buf[12];
    int len = snprintf(dec_buf, sizeof(dec_buf), "%lu", static_cast<unsigned long>(cp));
    if (len <= 0) return;

    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_KEY_DELAY_MS);

    for (int i = 0; i < len; ++i) {
        uint8_t d = static_cast<uint8_t>(dec_buf[i] - '0');
        uint8_t usage = (d == 0) ? HID_USAGE_KP_0 : static_cast<uint8_t>(HID_USAGE_KP_1 + (d - 1));
        sendRawReport(kbd, MOD_LALT, usage);
        delay(UNICODE_KEY_DELAY_MS);
        sendRawReport(kbd, MOD_LALT, 0x00);
        delay(UNICODE_KEY_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

// Linux: Ctrl+Shift+U -> hex -> Enter
inline void sendLinuxCodepoint(USBHIDKeyboard& kbd, uint32_t cp) {
    char hex_buf[10];
    int len = snprintf(hex_buf, sizeof(hex_buf), "%lx", static_cast<unsigned long>(cp));
    if (len <= 0) return;

    sendRawReport(kbd, MOD_LCTRL | MOD_LSHIFT, HID_USAGE_U);
    delay(UNICODE_KEY_DELAY_MS);
    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);

    for (int i = 0; i < len; ++i) {
        char c = hex_buf[i];
        uint8_t nibble = (c >= '0' && c <= '9') ? (c - '0') : (10 + (c - 'a'));
        sendRawReport(kbd, 0x00, nibbleToTopRowHidUsage(nibble));
        delay(UNICODE_KEY_DELAY_MS);
        sendRawReport(kbd, 0x00, 0x00);
        delay(UNICODE_KEY_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, HID_USAGE_ENTER);
    delay(UNICODE_KEY_DELAY_MS);
    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

// macOS (需在 macOS 添加 Unicode Hex Input 输入源): Option 按住 -> 4 位 UTF-16 Hex -> 释放
inline void sendMacHexUtf16Unit(USBHIDKeyboard& kbd, uint16_t u16) {
    sendRawReport(kbd, MOD_LALT, 0x00);
    delay(UNICODE_KEY_DELAY_MS);

    for (int shift = 12; shift >= 0; shift -= 4) {
        uint8_t nibble = (u16 >> shift) & 0x0F;
        sendRawReport(kbd, MOD_LALT, nibbleToTopRowHidUsage(nibble));
        delay(UNICODE_KEY_DELAY_MS);
        sendRawReport(kbd, MOD_LALT, 0x00);
        delay(UNICODE_KEY_DELAY_MS);
    }

    sendRawReport(kbd, 0x00, 0x00);
    delay(UNICODE_CHAR_COMMIT_MS);
}

inline void sendUnicodeCodepoint(USBHIDKeyboard& kbd, uint32_t cp) {
    BlueKbUnicodeMode mode = currentMode();

    if (mode == UNICODE_MODE_LINUX) {
        sendLinuxCodepoint(kbd, cp);
        return;
    }
    if (mode == UNICODE_MODE_WIN_DEC) {
        sendWinDecCodepoint(kbd, cp);
        return;
    }

    // WIN_HEX 与 MACOS 均按 UTF-16 编码单元发送（自动处理 > U+FFFF 的 Emoji / 扩展汉字代理对）
    if (cp <= 0xFFFF) {
        if (mode == UNICODE_MODE_MACOS) {
            sendMacHexUtf16Unit(kbd, static_cast<uint16_t>(cp));
        } else {
            sendWinHexUtf16Unit(kbd, static_cast<uint16_t>(cp));
        }
    } else if (cp <= 0x10FFFF) {
        uint32_t v = cp - 0x10000;
        uint16_t high_surrogate = static_cast<uint16_t>(0xD800 + (v >> 10));
        uint16_t low_surrogate  = static_cast<uint16_t>(0xDC00 + (v & 0x3FF));
        if (mode == UNICODE_MODE_MACOS) {
            sendMacHexUtf16Unit(kbd, high_surrogate);
            sendMacHexUtf16Unit(kbd, low_surrogate);
        } else {
            sendWinHexUtf16Unit(kbd, high_surrogate);
            sendWinHexUtf16Unit(kbd, low_surrogate);
        }
    }
}

// 解码单个 UTF-8 字符，返回消耗的字节数（非法字节安全回退为 1 字节）
inline size_t decodeUtf8One(const char* s, uint32_t& out_cp) {
    const uint8_t b0 = static_cast<uint8_t>(s[0]);
    if (b0 < 0x80) {
        out_cp = b0;
        return 1;
    }
    if ((b0 & 0xE0) == 0xC0) {
        const uint8_t b1 = static_cast<uint8_t>(s[1]);
        if ((b1 & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
            if (cp >= 0x80) {
                out_cp = cp;
                return 2;
            }
        }
    } else if ((b0 & 0xF0) == 0xE0) {
        const uint8_t b1 = static_cast<uint8_t>(s[1]);
        const uint8_t b2 = static_cast<uint8_t>(s[2]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) |
                          ((uint32_t)(b1 & 0x3F) << 6) |
                          (uint32_t)(b2 & 0x3F);
            if (cp >= 0x0800 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
                out_cp = cp;
                return 3;
            }
        }
    } else if ((b0 & 0xF8) == 0xF0) {
        const uint8_t b1 = static_cast<uint8_t>(s[1]);
        const uint8_t b2 = static_cast<uint8_t>(s[2]);
        const uint8_t b3 = static_cast<uint8_t>(s[3]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) |
                          ((uint32_t)(b1 & 0x3F) << 12) |
                          ((uint32_t)(b2 & 0x3F) << 6) |
                          (uint32_t)(b3 & 0x3F);
            if (cp >= 0x10000 && cp <= 0x10FFFF) {
                out_cp = cp;
                return 4;
            }
        }
    }
    out_cp = b0;
    return 1;
}

inline bool needsUnicodeInjection(uint32_t cp) {
#if BLUEKB_KEEP_LATIN_LAYOUT_CHARS
    return (cp >= 0x0250 && cp != 0x20AC);
#else
    return (cp >= 0x80);
#endif
}

} // namespace bluekb_unicode

/**
 * 通用桥接入口：将任意中英文混合 UTF-8 字符串按段切分：
 * - ASCII/原有布局字符段 -> 原样回调 original_typer(const char* sub_cstr)
 * - 中文/全角标点/Emoji  -> 走 Unicode HID 注入
 */
template <typename OriginalTyperFn>
inline void bluekb_type_utf8_with_unicode(
    USBHIDKeyboard& kbd,
    const char* utf8_str,
    OriginalTyperFn original_typer)
{
    if (!utf8_str || utf8_str[0] == '\0') {
        return;
    }

    // 检查是否为在线模式切换指令
    if (bluekb_unicode::tryHandleModeCommand(utf8_str)) {
        return;
    }

    const char* p = utf8_str;
    const char* ascii_chunk_start = nullptr;

    while (*p != '\0') {
        uint32_t cp = 0;
        size_t char_len = bluekb_unicode::decodeUtf8One(p, cp);

        if (bluekb_unicode::needsUnicodeInjection(cp)) {
            // 先把前面累积的英文/ASCII 片段交给原固件布局引擎输出
            if (ascii_chunk_start != nullptr && p > ascii_chunk_start) {
                std::string sub(ascii_chunk_start, static_cast<size_t>(p - ascii_chunk_start));
                original_typer(sub.c_str());
                ascii_chunk_start = nullptr;
            }
            // 输出当前中文/Unicode 字符
            bluekb_unicode::sendUnicodeCodepoint(kbd, cp);
        } else {
            if (ascii_chunk_start == nullptr) {
                ascii_chunk_start = p;
            }
        }
        p += char_len;
    }

    // 输出末尾剩余的英文/ASCII 片段
    if (ascii_chunk_start != nullptr && p > ascii_chunk_start) {
        std::string sub(ascii_chunk_start, static_cast<size_t>(p - ascii_chunk_start));
        original_typer(sub.c_str());
    }
}
