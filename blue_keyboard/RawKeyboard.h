////////////////////////////////////////////////////////////////////
// helper to send raw HID usages + modifiers
////////////////////////////////////////////////////////////////////
#pragma once
#include <Arduino.h>
#include "USBHIDKeyboard.h"
#include "USBHIDConsumerControl.h"
#include "USB.h"
#include <stdint.h>
#include <string.h>

extern USBHIDConsumerControl MediaControl;

// Thin helper to send raw HID usages + modifiers.
class RawKeyboard : public USBHIDKeyboard 
{
public:
	static constexpr uint8_t kHidUsageNumLock = 0x53;

	// 监听 Windows 下发的键盘指示灯状态 (bit0: NumLock, bit1: CapsLock, bit2: ScrollLock)
	void _onOutput(uint8_t report_id, const uint8_t* buffer, uint16_t len) override
	{
		if (buffer != nullptr && len >= 1) {
			m_ledMask = buffer[0];
			m_ledStateKnown = true;
		}
		USBHIDKeyboard::_onOutput(report_id, buffer, len);
	}

	inline bool isNumLockOn() const     { return (m_ledMask & 0x01u) != 0; }
	inline bool isCapsLockOn() const    { return (m_ledMask & 0x02u) != 0; }
	inline bool isLedStateKnown() const { return m_ledStateKnown; }

	// 发送 Alt+小键盘序列前确保电脑端 NumLock 处于开启状态
	void ensureNumLockOn()
	{
		bool toggled = false;

		// 若主机尚未主动同步过 LED 状态，点按 NumLock 触发主机回传；最多探测 3 次，每次最多 300ms
		if (!m_ledStateKnown && m_numLockProbes < 3) {
			++m_numLockProbes;
			sendRaw(0x00, kHidUsageNumLock);
			toggled = true;
			for (int i = 0; i < 60 && !m_ledStateKnown; ++i) {
				delay(5);
			}
		}

		// 若确认当前 NumLock 为关闭状态，点按一次将其开启并等待主机反馈
		if (m_ledStateKnown && !isNumLockOn()) {
			sendRaw(0x00, kHidUsageNumLock);
			toggled = true;
			for (int i = 0; i < 60 && !isNumLockOn(); ++i) {
				delay(5);
			}
		}

		if (toggled) {
			delay(60); // 等 LED / Alt+Numpad 通路真正稳定
		}
	}

	// mods bitmask: bit0 LCtrl, bit1 LShift, bit2 LAlt, bit3 LGUI,
	//               bit4 RCtrl, bit5 RShift, bit6 RAlt (AltGr), bit7 RGUI
	void sendRaw(uint8_t mods, uint8_t usage) 
	{
		if (mods == 0 && isConsumerUsage(usage)) {
			sendConsumerUsage(usage);
			return;
		}

		KeyReport rpt = {};           // press
		rpt.modifiers = mods;
		rpt.keys[0]   = usage;
		this->sendReport(&rpt);
		delay(2);

		KeyReport up = {};            // release
		this->sendReport(&up);
		delay(1);
	}

	// Convenience
	inline void tapUsage(uint8_t usage)            { sendRaw(0x00, usage); }
	inline void shiftUsage(uint8_t usage)          { sendRaw(0x02, usage); } // Left Shift
	inline void altGrUsage(uint8_t usage)          { sendRaw(0x40, usage); } // Right Alt
	inline void chord(uint8_t mods, uint8_t usage) { sendRaw(mods, usage);   }

	inline void sendKeyReportRaw(uint8_t modifiers, uint8_t key0)
	{
		KeyReport rpt = {};
		rpt.modifiers = modifiers;
		rpt.keys[0]   = key0;
		this->sendReport(&rpt);
	}

	static inline bool isConsumerUsage(uint8_t usage)
	{
		switch (usage) {
			case 0xCD: // Play/Pause
			case 0xB7: // Stop
			case 0xB5: // Next
			case 0xB6: // Prev
			case 0xB3: // Fast Forward
			case 0xB4: // Rewind
			case 0xE9: // Volume Up
			case 0xEA: // Volume Down
			case 0xE2: // Mute
				return true;
			default:
				return false;
		}
	}
	
private:
	volatile uint8_t m_ledMask = 0;
	volatile bool    m_ledStateKnown = false;
	uint8_t          m_numLockProbes = 0;

	void sendConsumerUsage(uint8_t usage) const
	{
		MediaControl.press(static_cast<uint16_t>(usage));
		MediaControl.release();
	}
};
