// mp_ble_service.cpp —— 独立的小程序 BLE Service（NimBLE-Arduino 1.4+/2.x）
// 与原有 6E400001 NUS / Wi-Fi 配网 / NVS AppKey / mTLS 完全解耦：
//   * 只 createService 一个新 Service；不调用 NimBLEServer::setCallbacks（由现有回调转发）
//   * 不设置任何 *_AUTHEN / *_ENCRYPT，不发起 SM 配对 -> 无系统 PIN 弹窗
//   * 支持多中心连接：按 conn_handle 维护独立的 nonce/鉴权/拼包状态
//
// 已适配 blue_keyboard 2.1.0 + NimBLE-Arduino 2.x（arduino-cli lib install "NimBLE-Arduino"）：
//  * 现有广播数据完全保留，mp_ble_apply_advertising() 只放宽连接白名单
//  * 现有 onConnect 的 startSecurity() 改成 mp_ble_defer_security()，小程序连接不发系统 PIN
//  * 打字任务排到 loop() 执行，避免在 NimBLE onWrite 回调里做长时间 Unicode 注入
//  * peer_mtu() 用 ble_gatt_mtu(conn)；若编译报未声明，把 MP_BLE_MTU_SOURCE 改成 2 或 3
#include "mp_ble_service.h"

#if MP_BLE_ENABLE

#include "mp_ble_proto.h"
#include "mp_ble_port.h"

#include <NimBLEDevice.h>
#include <map>
#include <vector>
#include <string>
#include <utility>
#include <cstring>
#include <cstdio>
#include <mbedtls/md.h>
#if defined(__has_include)
#if __has_include(<host/ble_gatt.h>)
#include <host/ble_gatt.h> // ble_gatt_mtu(conn_handle)：与固件使用 ble_gap_conn_find 的 host C API 同源
#endif
#endif

#if defined(ARDUINO)
#include <Arduino.h>
#define MP_MILLIS() millis()
#define MP_LOGI(...) Serial.printf(__VA_ARGS__)
#else
#include <esp_log.h>
#include <esp_timer.h>
#define MP_MILLIS() ((uint32_t)(esp_timer_get_time() / 1000))
#define MP_LOGI(...) ESP_LOGI("mp_ble", __VA_ARGS__)
#endif

namespace {

struct MpPeer {
  bool authed = false;
  bool assembling = false;
  bool mpClaimed = false; // 该连接已使用小程序 Service -> 不发起系统 PIN 配对
  uint8_t nonce[MP_AUTH_NONCE_LEN] = {0};
  uint16_t mtu = 23;
  uint16_t nextSeq = 1;
  uint32_t total = 0;
  uint32_t crc = 0;
  uint32_t lastMs = 0;
  uint8_t mode = MP_MODE_KEEP;
  std::vector<uint8_t> buf;
};

std::map<uint16_t, MpPeer> g_peers;
NimBLECharacteristic* g_rx = nullptr;
NimBLECharacteristic* g_tx = nullptr;
bool g_auth_required = false;
bool g_use_hmac = false;
uint8_t g_cur_mode = MP_MODE_GBK; // 现有固件默认模式；若不同请改此初值

std::map<uint16_t, uint32_t> g_secDue; // conn -> 延迟发起系统配对的时刻

// Unicode 注入耗时较长，不能在 NimBLE onWrite 回调里直接打字（与现有 g_framePending 同样的思路）
struct MpTextJob { uint16_t conn; std::vector<uint8_t> buf; };
std::vector<MpTextJob> g_jobs;

uint16_t peer_mtu(uint16_t conn) {
#if MP_BLE_MTU_SOURCE == 1
  uint16_t m = ble_gatt_mtu(conn); // 实际协商的 ATT MTU（iOS 可能为 23）
#elif MP_BLE_MTU_SOURCE == 2
  NimBLEServer* s = NimBLEDevice::getServer();
  uint16_t m = s ? s->getPeerMTU(conn) : 23;
#else
  uint16_t m = NimBLEDevice::getMTU();
#endif
  return (m >= 23) ? m : 23;
}

bool mp_notify(uint16_t conn, uint8_t type, uint16_t seq, const uint8_t* payload, size_t n) {
  if (!g_tx) return false;
  MpPeer& p = g_peers[conn];
  const size_t lim = (size_t)p.mtu - 3;
  if (MP_HDR_LEN + n > lim) {
    MP_LOGI("[mp_ble] notify too long: %u > %u\n", (unsigned)(MP_HDR_LEN + n), (unsigned)lim);
    return false;
  }
  std::vector<uint8_t> f(MP_HDR_LEN + n);
  mp_frame_make(type, seq, 0, payload, n, f.data(), f.size());
#if MP_BLE_NOTIFY_PER_CONN
  return g_tx->notify(f.data(), f.size(), conn);
#else
  (void)conn;
  // 与 blue_keyboard.ino 的 sendTX() 相同写法，NimBLE-Arduino 2.x 保证可用
  g_tx->setValue(f.data(), f.size());
  return g_tx->notify();
#endif
}

void mp_status(uint16_t conn, uint8_t code, uint16_t progress, uint16_t detail) {
  uint8_t pl[5];
  pl[0] = code; mp_wr16(pl + 1, progress); mp_wr16(pl + 3, detail);
  mp_notify(conn, MP_N_STATUS, 0, pl, sizeof(pl));
}

void mp_ack(uint16_t conn, uint8_t type, uint16_t seq, uint8_t code) {
  uint8_t pl[4] = {type, 0, 0, code};
  mp_wr16(pl + 1, seq);
  mp_notify(conn, MP_N_ACK, seq, pl, sizeof(pl));
}

void mp_reset(MpPeer& p) {
  p.assembling = false;
  p.total = p.crc = 0;
  p.nextSeq = 1;
  p.mode = MP_MODE_KEEP;
  p.buf.clear();
}

// HELLO: 14B payload -> 20B frame，MTU=23(iOS) 也不会被截断
void mp_hello(uint16_t conn) {
  MpPeer& p = g_peers[conn];
  p.authed = false;
  p.mpClaimed = true; // 订阅 CCCD = 小程序连接，跳过系统 PIN 配对
  p.mtu = peer_mtu(conn);
  for (size_t i = 0; i < MP_AUTH_NONCE_LEN; ++i)
    p.nonce[i] = (uint8_t)(mp_port_random() >> ((i & 3) * 8));
  uint8_t pl[14];
  pl[0] = 0x01 | 0x02;                                  // caps: UTF8 引擎 | 分包
  pl[1] = (uint8_t)((g_auth_required ? MP_HELLO_F_AUTH_REQUIRED : 0) |
                    (g_auth_required && !g_use_hmac ? MP_HELLO_F_PASSCODE : 0) |
                    MP_HELLO_F_MP_SERVICE | MP_HELLO_F_WRITE_NR);
  mp_wr16(pl + 2, p.mtu);
  pl[4] = g_cur_mode;
  pl[5] = (uint8_t)(MP_BLE_MAX_TEXT_BYTES / 1024);
  memcpy(pl + 6, p.nonce, MP_AUTH_NONCE_LEN);
  mp_notify(conn, MP_N_HELLO, 0, pl, sizeof(pl));
}

bool mp_expected_tag(const MpPeer& p, uint8_t out32[32]) {
  uint8_t key[32] = {0};
  size_t klen = sizeof(key);
  if (!mp_port_app_key(key, &klen) || !klen) return false;
  uint8_t msg[sizeof(MP_AUTH_DOMAIN) - 1 + MP_AUTH_NONCE_LEN];
  memcpy(msg, MP_AUTH_DOMAIN, sizeof(MP_AUTH_DOMAIN) - 1);
  memcpy(msg + sizeof(MP_AUTH_DOMAIN) - 1, p.nonce, MP_AUTH_NONCE_LEN);
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!info) return false;
  return mbedtls_md_hmac(info, key, klen, msg, sizeof(msg), out32) == 0;
}

bool mp_ct_eq(const uint8_t* a, const uint8_t* b, size_t n) {
  volatile uint8_t diff = 0;
  for (size_t i = 0; i < n; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}

const char* mp_mode_tag(uint8_t mode) {
  switch (mode) {
    case MP_MODE_GBK:       return "##U:GBK##";
    case MP_MODE_WINDEC:   return "##U:WINDEC##";
    case MP_MODE_SAFEASCII: return "##U:SAFEASCII##";
    case MP_MODE_RAWASCII:  return "##U:RAWASCII##";
    default: return nullptr;
  }
}

// 统一走「去换行口令匹配」；老固件若在 type 引擎内部解析口令，则退回直接喂 UTF-8
bool mp_inject_tag(const char* tag) {
  if (mp_port_inject_command(tag)) return true;
  return mp_port_type_utf8((const uint8_t*)tag, strlen(tag));
}

bool mp_inject_mode(uint8_t mode) {
  const char* tag = mp_mode_tag(mode);
  if (!tag) return false;
  if (!mp_inject_tag(tag)) return false;
  g_cur_mode = mode;
  return true;
}

bool mp_is_allowed_tag(const char* t) {
  return strcmp(t, "##U:GBK##") == 0 || strcmp(t, "##U:WINDEC##") == 0 ||
         strcmp(t, "##U:SAFEASCII##") == 0 || strcmp(t, "##U:RAWASCII##") == 0 ||
         strcmp(t, MP_BLE_WIN_SPACE_TAG) == 0;
}

// 拼包完成后：把 ##...## 口令抽出来注入，其余 UTF-8 段交给 bluekb_type_utf8_with_unicode
bool mp_process_text(const uint8_t* d, size_t n) {
  size_t seg = 0, i = 0;
  while (i < n) {
    if (i + 2 <= n && d[i] == '#' && d[i + 1] == '#') {
      size_t j = i + 2;
      while (j + 1 < n && !(d[j] == '#' && d[j + 1] == '#')) ++j;
      if (j + 1 < n) {
        size_t tagLen = j - i + 2;
        if (tagLen <= 24) {
          char tag[25] = {0};
          memcpy(tag, d + i, tagLen);
          if (mp_is_allowed_tag(tag)) {
            if (i > seg && !mp_port_type_utf8(d + seg, i - seg)) return false;
            if (!mp_inject_tag(tag)) return false;
            i = j + 2; seg = i;
            continue;
          }
        }
      }
    }
    ++i;
  }
  return (n > seg) ? mp_port_type_utf8(d + seg, n - seg) : true;
}

void mp_finalize(uint16_t conn, MpPeer& p, uint32_t crc) {
  const size_t n = p.buf.size();
  if (n != p.total || mp_crc32(p.buf.data(), n) != crc) {
    mp_status(conn, MP_S_CRC, 0, 0);
    mp_reset(p);
    return;
  }
  if (g_jobs.size() >= 2) { mp_status(conn, MP_S_BUSY, 0, 0); mp_reset(p); return; }
  MpTextJob job;
  job.conn = conn;
  job.buf.swap(p.buf); // 交给 loop() 里的 mp_ble_service_loop() 打字
  g_jobs.push_back(std::move(job));
  mp_status(conn, MP_S_OK, MP_PROGRESS_DONE, (uint16_t)(n & 0xFFFF)); // 已完整接收并排队
  mp_reset(p);
}

void mp_cmd(uint16_t conn, uint8_t op, uint8_t /*arg*/) {
  if (op >= MP_CMD_MODE_GBK && op <= MP_CMD_MODE_RAWASCII) {
    mp_status(conn, mp_inject_mode((uint8_t)op) ? MP_S_OK : MP_S_UNSUP_MODE, 0, 0);
    return;
  }
  switch (op) {
    case MP_CMD_WIN_SPACE:
      // 优先直接发 HID report；没有该 hook 时下发 ##K:WINSPACE## 口令（无换行）
      mp_status(conn, (mp_port_win_space() || mp_inject_tag(MP_BLE_WIN_SPACE_TAG))
                        ? MP_S_OK : MP_S_ENGINE, 0, 0);
      break;
    case MP_CMD_CANCEL:
      mp_reset(g_peers[conn]);
      mp_status(conn, MP_S_OK, 0, 0);
      break;
    case MP_CMD_GET_STATUS:
      mp_status(conn, MP_S_OK, 0, 0);
      break;
    default:
      mp_status(conn, MP_S_BAD_FRAME, 0, 0);
      break;
  }
}

void mp_on_frame(uint16_t conn, const uint8_t* d, size_t len) {
  MpPeer& p = g_peers[conn];
  p.lastMs = MP_MILLIS();
  p.mpClaimed = true;
  if (len < MP_HDR_LEN || d[0] != MP_MAGIC || d[1] != MP_VER) {
    mp_status(conn, MP_S_BAD_FRAME, 0, 0);
    return;
  }
  const uint8_t type = d[2];
  const uint16_t seq = mp_rd16(d + 4);
  const uint8_t* pl = d + MP_HDR_LEN;
  const size_t n = len - MP_HDR_LEN;

  switch (type) {
    case MP_T_HELLO_REQ: mp_hello(conn); return; // 换 nonce，需重新 AUTH
    case MP_T_AUTH: {
      if (!g_auth_required) { p.authed = true; mp_status(conn, MP_S_OK, 0, 0); return; }
      bool ok = false;
      if (g_use_hmac) {
        uint8_t expect[32] = {0};
        ok = n >= MP_AUTH_TAG_LEN && mp_expected_tag(p, expect) &&
             mp_ct_eq(pl, expect, MP_AUTH_TAG_LEN);
      } else {
        // 应用层轻量口令：AUTH payload = 口令 UTF-8，长度 <= MTU=23 时的 14B 上限
        const size_t plen = strlen(MP_BLE_AUTH_PASSCODE);
        ok = plen > 0 && plen <= 14 && n == plen &&
             mp_ct_eq(pl, (const uint8_t*)MP_BLE_AUTH_PASSCODE, plen);
      }
      if (!ok) { mp_status(conn, MP_S_AUTH, 0, 0); return; }
      p.authed = true;
      mp_status(conn, MP_S_OK, 0, 0);
      return;
    }
    case MP_T_PING:
      mp_notify(conn, MP_N_PONG, 0, nullptr, 0);
      return;
    default:
      break;
  }

  if (g_auth_required && !p.authed) { mp_status(conn, MP_S_AUTH, 0, 0); return; }

  switch (type) {
    case MP_T_TEXT_BEGIN: {
      if (n < 11) { mp_status(conn, MP_S_BAD_FRAME, 0, 0); return; }
      const uint32_t total = mp_rd32(pl);
      const uint32_t crc = mp_rd32(pl + 6);
      const uint8_t mode = pl[10];
      if (total == 0 || total > MP_BLE_MAX_TEXT_BYTES) { mp_status(conn, MP_S_TOO_LONG, 0, 0); return; }
      if (mode > MP_MODE_RAWASCII) { mp_status(conn, MP_S_UNSUP_MODE, 0, 0); return; }
      mp_reset(p);
      if (mode != MP_MODE_KEEP && !mp_inject_mode(mode)) {
        mp_status(conn, MP_S_UNSUP_MODE, 0, 0); return;
      }
      p.total = total; p.crc = crc; p.mode = mode;
      p.nextSeq = 1; p.assembling = true; p.lastMs = MP_MILLIS();
      p.buf.reserve(total);
      return;
    }
    case MP_T_TEXT_CHUNK: {
      if (!p.assembling) { mp_ack(conn, type, 1, MP_S_BAD_FRAME); return; }
      if (seq != p.nextSeq || seq == 0) { mp_ack(conn, type, p.nextSeq, MP_S_TIMEOUT); return; }
      if (p.buf.size() + n > p.total) { mp_status(conn, MP_S_TOO_LONG, 0, 0); mp_reset(p); return; }
      p.buf.insert(p.buf.end(), pl, pl + n);
      ++p.nextSeq;
      p.lastMs = MP_MILLIS();
      if (p.buf.size() == p.total) mp_finalize(conn, p, p.crc);
      return;
    }
    case MP_T_TEXT_END: {
      if (n < 4) { mp_status(conn, MP_S_BAD_FRAME, 0, 0); return; }
      if (!p.assembling || p.buf.size() < p.total) {
        mp_status(conn, MP_S_TIMEOUT, 0, p.nextSeq); // 小程序据此续传
        return;
      }
      mp_finalize(conn, p, mp_rd32(pl));
      return;
    }
    case MP_T_CMD:
      if (n < 1) { mp_status(conn, MP_S_BAD_FRAME, 0, 0); return; }
      mp_cmd(conn, pl[0], n > 1 ? pl[1] : 0);
      return;
    default:
      mp_status(conn, MP_S_BAD_FRAME, 0, 0);
      return;
  }
}

class MpRxCallbacks : public NimBLECharacteristicCallbacks {
 public:
#if MP_BLE_NIMBLE_LEGACY_CALLBACKS
  void onWrite(NimBLECharacteristic* c, ble_gap_conn_desc* desc) override {
    auto v = c->getValue();
    mp_on_frame(desc ? desc->conn_handle : 0, (const uint8_t*)v.data(), v.size());
  }
#else
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo& connInfo) override {
    auto v = c->getValue();
    mp_on_frame(connInfo.getConnHandle(), (const uint8_t*)v.data(), v.size());
  }
#endif
};

class MpTxCallbacks : public NimBLECharacteristicCallbacks {
 public:
#if MP_BLE_NIMBLE_LEGACY_CALLBACKS
  void onSubscribe(NimBLECharacteristic*, ble_gap_conn_desc* desc, uint16_t subValue) override {
    if ((subValue & 0x0001) && desc) mp_hello(desc->conn_handle);
  }
#else
  void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& connInfo, uint16_t subValue) override {
    if (subValue & 0x0001) mp_hello(connInfo.getConnHandle());
  }
#endif
};

} // namespace

extern "C" {

bool mp_ble_service_init(void* serverPtr) {
  NimBLEServer* server = static_cast<NimBLEServer*>(serverPtr); // 现有 createServer() 的返回值
  if (!server) return false;
  NimBLEService* s = server->createService(NimBLEUUID(MP_SRV_UUID));
  if (!s) return false;
  // 普通 WRITE / WRITE_NR + NOTIFY；不加 READ_AUTHEN / WRITE_AUTHEN -> 不触发系统 PIN 配对弹窗
  g_rx = s->createCharacteristic(NimBLEUUID(MP_CHR_RX_UUID),
                                 NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  g_tx = s->createCharacteristic(NimBLEUUID(MP_CHR_TX_UUID), NIMBLE_PROPERTY::NOTIFY);
  if (!g_rx || !g_tx) return false;
  g_rx->setCallbacks(new MpRxCallbacks());
  g_tx->setCallbacks(new MpTxCallbacks());
  s->start(); // NimBLE-Arduino 自动为 NOTIFY 特征挂 0x2902 CCCD

  uint8_t key[32] = {0};
  size_t klen = sizeof(key);
  g_use_hmac = mp_port_app_key(key, &klen) && klen > 0;
  const size_t plen = strlen(MP_BLE_AUTH_PASSCODE);
  g_auth_required = (MP_BLE_AUTH_REQUIRED != 0) && (g_use_hmac || (plen > 0 && plen <= 14));
  MP_LOGI("[mp_ble] service up, auth=%d hmac=%d\n", (int)g_auth_required, (int)g_use_hmac);
  return true;
}

void mp_ble_relax_scan_filter(void) {
#if MP_BLE_RELAX_CONNECT_FILTER
  NimBLEAdvertising* p = NimBLEDevice::getAdvertising();
  if (p) p->setScanFilter(false /*scan-any*/, false /*connect-any*/);
#endif
}

void mp_ble_apply_advertising(void) {
  // 现有 blue_keyboard 广播已满足要求，绝不覆盖：
  //  adv: Flags(3) + Manufacturer 0xFFFF/'B','K',model,...,MACtail(14) = 17B
  //  scan rsp: name + Complete UUID128 6E400001(18) <= 31B
  // 小程序按 advertisData 里的 'B','K' + modelId 识别，不依赖 iOS 隐藏的 MAC。
  // 唯一需要动的是：首次配对后固件会切到 connect-whitelist-only，未绑定手机连不上。
  mp_ble_relax_scan_filter();
  MP_LOGI("[mp_ble] advertising kept, filter relaxed=%d\n", (int)MP_BLE_RELAX_CONNECT_FILTER);
}

void mp_ble_defer_security(uint16_t conn_handle) {
  g_secDue[conn_handle] = MP_MILLIS() + MP_BLE_SECURITY_DELAY_MS;
}

void mp_ble_service_on_connect(uint16_t conn_handle) {
  MpPeer& p = g_peers[conn_handle];
  p = MpPeer();
  p.mtu = peer_mtu(conn_handle);
  p.lastMs = MP_MILLIS();
  MP_LOGI("[mp_ble] conn=%u mtu=%u\n", (unsigned)conn_handle, (unsigned)p.mtu);
#if MP_BLE_RESTART_ADV_ON_CONNECT
  NimBLEDevice::startAdvertising(); // 允许多个中心设备同时连接，超过上限时 NimBLE 自行拒绝
#endif
}

void mp_ble_service_on_disconnect(uint16_t conn_handle) {
  g_peers.erase(conn_handle);
  g_secDue.erase(conn_handle);
}

void mp_ble_service_loop(void) {
  const uint32_t now = MP_MILLIS();
  // 每轮处理一个已拼好的文本任务，避免阻塞 NimBLE 回调
  if (!g_jobs.empty()) {
    MpTextJob job = std::move(g_jobs.front());
    g_jobs.erase(g_jobs.begin());
    if (!mp_process_text(job.buf.data(), job.buf.size())) {
      MP_LOGI("[mp_ble] conn=%u output engine failed\n", (unsigned)job.conn);
    }
  }
  // 延迟配对：小程序在窗口内订阅/写入本 Service -> 完全跳过系统 PIN 弹窗；
  // 老 BluKeyborg 客户端无本 Service -> 延迟后照常 startSecurity()，原链路不变。
  for (auto it = g_secDue.begin(); it != g_secDue.end(); ) {
    if ((int32_t)(now - it->second) < 0) { ++it; continue; }
    const uint16_t h = it->first;
    it = g_secDue.erase(it);
    auto pit = g_peers.find(h);
    if (pit != g_peers.end() && pit->second.mpClaimed) {
      MP_LOGI("[mp_ble] conn=%u is mini-program, skip PIN pairing\n", (unsigned)h);
      continue;
    }
    NimBLEDevice::startSecurity(h);
  }
  for (auto& kv : g_peers) {
    MpPeer& p = kv.second;
    if (p.assembling && (uint32_t)(now - p.lastMs) > MP_BLE_ASSEMBLY_TIMEOUT_MS) {
      mp_status(kv.first, MP_S_TIMEOUT, 0, p.nextSeq); // 小程序从 nextSeq 续传
      mp_reset(p);
    }
  }
}

} // extern "C"
#endif // MP_BLE_ENABLE
