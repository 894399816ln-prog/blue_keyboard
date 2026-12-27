////////////////////////////////////////////////////////////////////
// Open the NVS "app" namespace once for read/write access.
// Safe to call multiple times; it will only open on first use.
////////////////////////////////////////////////////////////////////
#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include "mp_ble_config.h"   // MP_BLE_SKIP_SETUP_PORTAL：恢复出厂时是否保留 setup_done
#include <esp_random.h>      // esp_random()：设备根密钥自生成
// esp_read_mac, ESP_MAC_BT 
#include <esp_mac.h>  

/////////
// Board models - use in pin config etc
#define BLUKEY_BOARD_LILYGO_TDONGLE_S3   				1 // current default LilyGO (TFT + APA102 pins etc)
#define BLUKEY_BOARD_LILYGO_S3_TQT						2 // LIlyGO T-QT ESP32S3-FN4R2 (4MB Flash, 2MB PSRAM) and ESP32S3-N8 (8MB Flash, No PSRAM) - no led
#define BLUKEY_BOARD_ESP32S3_ZERO	  	 				3 // headless variant waveshare (no TFT)
#define BLUKEY_BOARD_WAVESHARE_ESP32S3_DISPLAY147		4 // Waveshare ESP32-S3 1.47" Display 
#define BLUKEY_BOARD_ESP32S3_XIAO_PLUS					5 // Seeed Studio XIAO ESP32S3 Plus
// define board to create frimware for
#define BLUKEY_BOARD BLUKEY_BOARD_LILYGO_TDONGLE_S3

// -----------------------------------------------------------------------------
// Build-time feature flags
// -----------------------------------------------------------------------------
// Set to 1 for dongles without TFT/LCD display.
// You can also override this from the build system with -DNO_DISPLAY=1
#ifndef NO_DISPLAY
#define NO_DISPLAY 0
#endif
// also led
#ifndef NO_LED
#define NO_LED 0
#endif
// Rgb led
#ifndef NO_RGB_LED
#define NO_RGB_LED 0
#endif


// Protocol / firmware identifiers 
#define PROTO_VER "1.6"
#define FW_VER    "2.1.0"

/////////////////////////////
// *** DEBUG ***
#define DEBUG_ENABLED 1
#include "debug_utils.h"
/////////////////////////////

// locals
#include "layout_kb_profiles.h"  // for KeyboardLayout + extern m_nKeyboardLayout


// Global Preferences object 
extern Preferences gPrefs;

extern String g_BleName;  

extern bool g_allowPairing; 
extern bool g_allowMultiApp; 
extern bool g_allowMultiDev;

extern uint8_t g_appKey[32];
extern bool    g_appKeySet;

// 每设备身份：统一固件刷任意多台，首次上电自生成并持久化，云端登记同一份
extern char    g_devId[18];      // "NWXZS" + 12 位随机 hex = 17 字符，NUL 结尾
extern uint8_t g_devSecret[32];  // 设备根密钥，绝不落盘到小程序；仅激活时上报云端一次

// --- New NVS keys for initial web setup ---
static const char* const NVS_KEY_SETUP_DONE   = "setup_done";   // 0/1
static const char* const NVS_KEY_BLE_NAME     = "ble_name";     // string
static const char* const NVS_KEY_PW_SALT      = "pw_salt";      // 16 bytes
static const char* const NVS_KEY_PW_VERIF     = "pw_verif";     // 32 bytes (HMAC/PBKDF2 result)
static const char* const NVS_KEY_PW_ITERS     = "pw_iters";     // uint32

////////////////////////////////////////////////////////////////////
// Ensure NVS namespace is open for RW access
////////////////////////////////////////////////////////////////////
static void ensurePrefsOpenRW()
{
    static bool opened = false;
    if (!opened)
    {
        // Change "app" to any other namespace if you prefer
        if (!gPrefs.begin("app", /*readOnly=*/false))
        {
            DPRINTLN("[Settings] Failed to open NVS namespace 'app'");
        }
        else
        {
            opened = true;
            // DPRINTLN("[Settings] NVS namespace 'app' opened");
        }
    }
}

// -----------------------------------------------------------------------------
// Internal NVS keys
// -----------------------------------------------------------------------------
static const char* const NVS_KEY_LAYOUT    = "kb_layout";
static const char* const NVS_KEY_ALLOWPAIR = "allowPair";
static const char* const NVS_KEY_ALLOW_MULTI_APP = "allowMApp";
static const char* const NVS_KEY_ALLOW_MULTI_DEV = "allowMDev";
static const char* const NVS_KEY_BLE_PASSKEY = "ble_pin";
// app key generation/persistent storage
static const char* const NVS_KEY_APPKEY     = "app_key32";   // 32 bytes
static const char* const NVS_KEY_APPKEY_SET = "app_key_set"; // 0/1
static const char* const NVS_KEY_DEV_ID     = "dev_id";      // string, "NWXZS" + 12 hex
static const char* const NVS_KEY_DEV_SECRET = "dev_secret";  // 32 bytes

////////////////////////////////////////////////////////////////////
// Keyboard layout (stored as uint8_t enum in NVS)
////////////////////////////////////////////////////////////////////
static void loadLayoutFromNVS()
{
    ensurePrefsOpenRW();
    uint8_t raw = gPrefs.getUChar(
        NVS_KEY_LAYOUT,
        static_cast<uint8_t>(KeyboardLayout::US_WINLIN));

    if (raw < 1 || raw > 100)
        raw = static_cast<uint8_t>(KeyboardLayout::US_WINLIN);

    m_nKeyboardLayout = static_cast<KeyboardLayout>(raw);
}

static void saveLayoutToNVS(KeyboardLayout id)
{
    ensurePrefsOpenRW();
    gPrefs.putUChar(NVS_KEY_LAYOUT, static_cast<uint8_t>(id));
}

////////////////////////////////////////////////////////////////////
// Pairing-lock flag
//
// true  = pairing window open (any central can pair)
// false = locked to already-bonded centrals only
////////////////////////////////////////////////////////////////////
static bool getAllowPairing()
{
    return( g_allowPairing );
}

static void savePairingFlagToNVS(bool allow)
{
    ensurePrefsOpenRW();
    gPrefs.putUChar(NVS_KEY_ALLOWPAIR, allow ? 1 : 0);
    g_allowPairing = allow;
}

static void loadPairingFlagFromNVS()
{
    ensurePrefsOpenRW();
    uint8_t v = gPrefs.getUChar(NVS_KEY_ALLOWPAIR, 1);
    g_allowPairing = (v != 0);
}

static void setAllowPairing(bool allow)
{
    savePairingFlagToNVS(allow);
}

////////////////////////////////////////////////////////////////////
// Multi-app provisioning and multi-device pairing flags.
// These are persisted in NVS but cached in RAM for quick access.
////////////////////////////////////////////////////////////////////
static bool getAllowMultiAppProvisioning()
{
    return( g_allowMultiApp );
}

static bool getAllowMultiDevicePairing()
{
    return( g_allowMultiDev );
}

static void saveAllowMultiAppToNVS(bool allow)
{
    ensurePrefsOpenRW();
    gPrefs.putUChar(NVS_KEY_ALLOW_MULTI_APP, allow ? 1 : 0);
    g_allowMultiApp = allow;
}

static void saveAllowMultiDeviceToNVS(bool allow)
{
    ensurePrefsOpenRW();
    gPrefs.putUChar(NVS_KEY_ALLOW_MULTI_DEV, allow ? 1 : 0);
    g_allowMultiDev = allow;
}

static void loadAllowMultiAppFromNVS()
{
    ensurePrefsOpenRW();
    uint8_t v = gPrefs.getUChar(NVS_KEY_ALLOW_MULTI_APP, 0);
    g_allowMultiApp = (v != 0);
}

static void loadAllowMultiDeviceFromNVS()
{
    ensurePrefsOpenRW();
    uint8_t v = gPrefs.getUChar(NVS_KEY_ALLOW_MULTI_DEV, 0);
    g_allowMultiDev = (v != 0);
}

static void setAllowMultiAppProvisioning(bool allow)
{
    saveAllowMultiAppToNVS(allow);
}

static void setAllowMultiDevicePairing(bool allow)
{
    saveAllowMultiDeviceToNVS(allow);
}

////////////////////////////////////////////////////////////////////
// If a 32-byte AppKey exists in NVS, load it into g_appKey.
// Otherwise generate a random 32-byte key and store it.
//
// g_appKeySet only indicates whether the key was marked "provisioned"
// (e.g. derived from user password); the key itself always exists after this.
////////////////////////////////////////////////////////////////////
static void loadOrGenAppKeyForMTLS()
{
    ensurePrefsOpenRW();
    //g_appKeySet = (gPrefs.getUChar(NVS_KEY_APPKEY_SET, 0) != 0);
	g_appKeySet = (gPrefs.getUChar(NVS_KEY_APPKEY_SET, 0) != 0);	

    size_t sz = 32;
    if( gPrefs.getBytesLength(NVS_KEY_APPKEY) == 32 &&
        gPrefs.getBytes(NVS_KEY_APPKEY, g_appKey, sz) == 32 ) 
	{
        return; // key exists
    }

    for( int i=0; i<32; ++i ) g_appKey[i] = (uint8_t)esp_random();
    gPrefs.putBytes( NVS_KEY_APPKEY, g_appKey, 32 );
}

static const uint8_t* getAppKey() { return g_appKey; }
static bool isAppKeyMarkedSet()   { return g_appKeySet; }
static void markAppKeySet()       
{
	ensurePrefsOpenRW(); 
	gPrefs.putUChar(NVS_KEY_APPKEY_SET, 1); 
	g_appKeySet = true; 
}

////////////////////////////////////////////////////////////////////
// Remove AppKey + setup-related keys from NVS and clear in-RAM copy.
// Used by factory reset.
////////////////////////////////////////////////////////////////////
static inline void clearAppKeyAndFlag()
{
    ensurePrefsOpenRW();
    gPrefs.remove(NVS_KEY_APPKEY);
    gPrefs.remove(NVS_KEY_APPKEY_SET);
	
	// remove all setup flags back to default
#if MP_BLE_SKIP_SETUP_PORTAL
	// 跳过配网模式下 setup_done 是进入 BLE 的门禁，清掉会导致重启回 SoftAP / 无法出 BLE
	gPrefs.putUChar(NVS_KEY_SETUP_DONE, 1);
#else
	gPrefs.remove(NVS_KEY_SETUP_DONE);
#endif
	gPrefs.remove(NVS_KEY_BLE_NAME);
	gPrefs.remove(NVS_KEY_PW_SALT);
	gPrefs.remove(NVS_KEY_PW_VERIF);
	gPrefs.remove(NVS_KEY_PW_ITERS);
		
    memset(g_appKey, 0, 32);
    g_appKeySet = false;
}

// Has the initial web setup been completed 
static inline bool isSetupDone() 
{
    ensurePrefsOpenRW();
    return gPrefs.getUChar(NVS_KEY_SETUP_DONE, 0) != 0;
}

// Set or clear the "setup completed" marker in NVS
static inline void setSetupDone(bool v) 
{
    ensurePrefsOpenRW();
    gPrefs.putUChar(NVS_KEY_SETUP_DONE, v ? 1 : 0);
}

////////////////////////////////////////////////////////////////////
// - loadBleName() / saveBleName() store a user-defined name in NVS.
// - computeDefaultBleName() builds the name from g_devId ("NWXZS" + 12 random hex).
// - initBleNameGlobal() picks NVS name or falls back to the dev_id-based default.
////////////////////////////////////////////////////////////////////
static inline String loadBleName() 
{
    ensurePrefsOpenRW();
    return gPrefs.getString(NVS_KEY_BLE_NAME, "BlueKeyboard");
}

static inline void saveBleName(const String& name) 
{
    ensurePrefsOpenRW();
    gPrefs.putString( NVS_KEY_BLE_NAME, name );
}

////////////////////////////////////////////////////////////////////
// Password KDF params used by web setup (salt, verifier, iterations)
////////////////////////////////////////////////////////////////////
static inline void savePwKdf(const uint8_t* salt16, const uint8_t* verif32, uint32_t iters) 
{
    ensurePrefsOpenRW();
    gPrefs.putBytes(NVS_KEY_PW_SALT,  salt16, 16);
    gPrefs.putBytes(NVS_KEY_PW_VERIF, verif32, 32);
    gPrefs.putUInt(NVS_KEY_PW_ITERS, iters);
}

static inline bool loadPwKdf(uint8_t* salt16_out, uint8_t* verif32_out, uint32_t* iters_out) 
{
    ensurePrefsOpenRW();
    if (gPrefs.getBytesLength(NVS_KEY_PW_SALT)  != 16) return false;
    if (gPrefs.getBytesLength(NVS_KEY_PW_VERIF) != 32) return false;
    size_t sz = 16; gPrefs.getBytes(NVS_KEY_PW_SALT,  salt16_out, sz);
    sz = 32; gPrefs.getBytes(NVS_KEY_PW_VERIF, verif32_out, sz);
    *iters_out = gPrefs.getUInt(NVS_KEY_PW_ITERS, 10000);
    return( true );
}

////////////////////////////////////////////////////////////////////
// 广播名与 dev_id 同源：g_devId = "NWXZS" + 12 位随机 hex（首台上电生成，存 NVS）。
// 名称只作识别，不作身份凭据；量产不提供改名入口。
////////////////////////////////////////////////////////////////////
static inline String computeDefaultBleName()
{
	char buf[32];
	snprintf(buf, sizeof(buf), "NWXZS-%s", g_devId[0] ? (g_devId + 5) : "000000000000");
	return( String(buf) );
}

// init the ble name here
static inline void initBleNameGlobal()
{
	g_BleName = loadBleName();
	const String want = computeDefaultBleName();

	// 旧版 "NWXZS-XXXX"（4 hex）自动升级成 12 hex 版本，避免 NVS 里存着旧名不更新
	if( g_BleName.length() < 3 || g_BleName == "BlueKeyboard" ||
	    (g_BleName.startsWith("NWXZS-") && g_BleName != want) )
	{
		g_BleName = want;
		// Store the generated default so it stays stable across reboots
		saveBleName( g_BleName );	
	}
}

////////////////////////////////////////////////////////////////////
// BLE passkey helper
// Store a single 6-digit passkey in NVS and reuse it across reboots.
////////////////////////////////////////////////////////////////////
static inline uint32_t loadOrGenBlePasskey()
{
    ensurePrefsOpenRW();

    uint32_t pin = gPrefs.getUInt(NVS_KEY_BLE_PASSKEY, 0);
    if( pin < 100000UL || pin > 999999UL )
    {
        pin = (esp_random() % 900000UL) + 100000UL;
        gPrefs.putUInt(NVS_KEY_BLE_PASSKEY, pin);
    }
    return( pin );
}

////////////////////////////////////////////////////////////////////
static inline void clearBlePasskey()
{
    ensurePrefsOpenRW();
    gPrefs.remove(NVS_KEY_BLE_PASSKEY);
}

////////////////////////////////////////////////////////////////////
// - Opens NVS namespace.
// - Initialises global BLE name (NVS or MAC-based default).
// - Loads keyboard layout (with sane default).
// - Loads pairing flag (default: pairing allowed).
// - Loads or generates MTLS AppKey.
// Call once from setup().
////////////////////////////////////////////////////////////////////
// 统一固件：每台首次上电用 esp_random() 生成 6B -> "NWXZS" + 12 位 hex 公开 dev_id，
// 以及 32B dev_secret；存进 NVS 后保持不变。云端在首次激活时登记同一份，之后用它签短期票据。
// 不再从 BT MAC 派生：MAC 出厂固化且只有末尾 2 字节可用（65536 种），量产会碰撞。
static void loadOrGenDeviceIdentity()
{
    ensurePrefsOpenRW();
    String saved = gPrefs.getString(NVS_KEY_DEV_ID, "");
    // 旧版 10 字符 "NWXZSXXXX" 自动升级为 17 字符 "NWXZS" + 12 hex
    if (saved.length() == 17 && saved.startsWith("NWXZS")) {
        strncpy(g_devId, saved.c_str(), sizeof(g_devId) - 1);
    } else {
        uint8_t rnd[6];
        for (int i = 0; i < 6; ++i) rnd[i] = (uint8_t)(esp_random() & 0xFF);
        snprintf(g_devId, sizeof(g_devId), "NWXZS%02X%02X%02X%02X%02X%02X",
                 rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5]);
        gPrefs.putString(NVS_KEY_DEV_ID, String(g_devId));
    }

    if (gPrefs.getBytesLength(NVS_KEY_DEV_SECRET) == 32) {
        gPrefs.getBytes(NVS_KEY_DEV_SECRET, g_devSecret, 32);
    } else {
        for (int i = 0; i < 32; ++i) g_devSecret[i] = (uint8_t)(esp_random() & 0xFF);
        gPrefs.putBytes(NVS_KEY_DEV_SECRET, g_devSecret, 32);
    }
    // 刷完上电即可从串口读出每台的码，无需产线预置
    DPRINTLN(String("[mp_ble] dev_id=") + String(g_devId));
}

static void initSettings()
{
    ensurePrefsOpenRW();
    loadOrGenDeviceIdentity();
	(void)loadOrGenBlePasskey();
	
	// initiliaze load ble name
	initBleNameGlobal();

    // Load keyboard layout
    uint8_t raw = gPrefs.getUChar(
        NVS_KEY_LAYOUT,
        static_cast<uint8_t>(KeyboardLayout::US_WINLIN));

    if (raw < 1 || raw > 100)
        raw = static_cast<uint8_t>(KeyboardLayout::US_WINLIN);

    m_nKeyboardLayout = static_cast<KeyboardLayout>(raw);

    // Load pairing flag
    uint8_t v = gPrefs.getUChar(NVS_KEY_ALLOWPAIR, 1);
    g_allowPairing = (v != 0);
	
    // Load multi-app / multi-device flags
    loadAllowMultiAppFromNVS();
    loadAllowMultiDeviceFromNVS();	
	
    // load if app key was set
   loadOrGenAppKeyForMTLS();
}
