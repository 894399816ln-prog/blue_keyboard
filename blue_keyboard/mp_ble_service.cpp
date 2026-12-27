// mp_ble_service.cpp —— 独立的小程序 BLE Service（已验证 NimBLE-Arduino 2.6.1 API）
// 与原有 6E400001 NUS / Wi-Fi 配网 / NVS AppKey / mTLS 完全解耦：
//   * 只 createService 一个新 Service；不调用 NimBLEServer::setCallbacks（由现有回调转发）
//   * 不设置任何 *_AUTHEN / *_ENCRYPT，不发起 SM 配对 -> 无系统 PIN 弹窗
//   * 支持多中心连接：按 conn_handle 维护独立的 nonce/鉴权/拼包状态
//
// 已适配 blue_keyboard 2.1.0 + NimBLE-Arduino 2.x（arduino-cli lib install "NimBLE-Arduino"）：
//  * 现有广播数据完全保留，mp_ble_apply_advertising() 只放宽连接白名单
//  * 现有 onConnect 的 startSecurity() 改成 mp_ble_defer_security()，小程序连接不发系统 PIN
//  * 打字任务排到 loop() 执行，避免在 NimBLE onWrite 回调里做长时间 Unicode 注入
//  * peer_mtu() 用 NimBLE 2.6.1 的 ble_att_mtu(conn)（getPeerMTU() 的内部实现）
//    若某版本报未声明，把 MP_BLE_MTU_SOURCE 改成 3（NimBLEDevice::getMTU() 兜底）
#include "mp_ble_service.h"

#if MP_BLE_ENABLE

#include "mp_ble_proto.h"
#include "mp_ble_port.h"

#include <NimBLEDevice.h>
#include <map>
#include <vector>
#include <string>
#include <utility>
#include <mutex>
#include <cstring>
#include <cstdio>
#include <mbedtls/md.h>
#if defined(__has_include)
#if __has_include(<host/ble_att.h>)
#include <host/ble_att.h> // ble_att_mtu(conn_handle)：2.6.1 的 NimBLEServer::getPeerMTU() 就是它的包装
#endif
#endif

#if defined(ARDUINO)
#include <Arduino.h>
#define MP_MILLIS() millis()
#define MP_DELAY(ms) delay(ms)
#define MP_LOGI(...) Serial.printf(__VA_ARGS__)
#else
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#define MP_MILLIS() ((uint32_t)(esp_timer_get_time() / 1000))
#define MP_DELAY(ms) vTaskDelay(pdMS_TO_TICKS(ms))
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

// 所有会碰 Keyboard / config().mode 的动作都排到 loop() 串行执行，
// 避免 NimBLE onWrite 回调里的命令与打字任务交错 HID report / 中途改模式。
#define MP_JOB_TEXT 0
#define MP_JOB_CMD  1
struct MpJob {
  uint16_t conn;
  uint8_t kind;
  uint8_t op;    // MP_JOB_CMD 时的 opcode
  uint8_t arg;   // MP_JOB_CMD 时的 CMD arg（SET_CONFIG 的配置位）
  uint8_t mode;  // MP_JOB_TEXT 时 TEXT_BEGIN 指定的模式（MP_MODE_KEEP = 不改）
  std::vector<uint8_t> buf;
};
std::vector<MpJob> g_jobs; // 由 NimBLE 回调入队、loop() 出队，必须加锁
std::mutex g_jobs_mtx;

// 当前正在 loop() 里执行的任务：文本按段切片执行，段间可上报进度并响应 CANCEL
MpJob g_active;
volatile bool g_activeValid = false;
size_t g_activePos = 0;
volatile bool g_cancel = false;

size_t mp_queue_size(void) {
  std::lock_guard<std::mutex> lk(g_jobs_mtx);
  return g_jobs.size();
}
void mp_queue_push(MpJob&& job) {
  std::lock_guard<std::mutex> lk(g_jobs_mtx);
  g_jobs.push_back(std::move(job));
}
bool mp_queue_pop(MpJob& out) {
  std::lock_guard<std::mutex> lk(g_jobs_mtx);
  if (g_jobs.empty()) return false;
  out = std::move(g_jobs.front());
  g_jobs.erase(g_jobs.begin());
  return true;
}
void mp_queue_clear(void) {
  std::lock_guard<std::mutex> lk(g_jobs_mtx);
  g_jobs.clear();
}
bool mp_busy(void) { return g_activeValid || mp_queue_size() > 0; }

uint16_t peer_mtu(uint16_t conn) {
#if MP_BLE_MTU_SOURCE == 3
  uint16_t m = NimBLEDevice::getMTU(); // 全局 preferred MTU(185)，非实际协商值，仅作兜底
#else
  uint16_t m = ble_att_mtu(conn); // NimBLE host C API：该连接实际协商的 ATT MTU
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

// 小程序链路里所有模式口令都走会话级（不写 NVS）；账号侧档案才是配置主副本。
// 老类型引擎若在内部解析口令，则退回直接喂 UTF-8。
bool mp_inject_tag(const char* tag) {
  if (mp_port_inject_mode_runtime(tag)) return true;
  if (mp_port_inject_command(tag)) return true; // ##K:WINSPACE## 等
  return mp_port_type_utf8((const uint8_t*)tag, strlen(tag));
}

bool mp_inject_mode(uint8_t mode) {
  const char* tag = mp_mode_tag(mode);
  if (!tag) return false;
  if (!mp_inject_tag(tag)) return false;
  // SAFEASCII/RAWASCII 只切 safeAscii 开关，不改变 config().mode
  if (mode == MP_MODE_GBK || mode == MP_MODE_WINDEC) g_cur_mode = mode;
  return true;
}

bool mp_is_allowed_tag(const char* t) {
  return strcmp(t, "##U:GBK##") == 0 || strcmp(t, "##U:WINDEC##") == 0 ||
         strcmp(t, "##U:SAFEASCII##") == 0 || strcmp(t, "##U:RAWASCII##") == 0 ||
         strcmp(t, MP_BLE_WIN_SPACE_TAG) == 0;
}

// 把切片终点退到 UTF-8 字符边界，并保证不会把 ## 口令从中间劈开
size_t mp_slice_end(const uint8_t* d, size_t n, size_t pos, size_t want) {
  size_t e = (want < n) ? want : n;
  while (e > pos && e < n && (d[e] & 0xC0) == 0x80) --e;
  if (e > pos && e < n && d[e - 1] == '#' && d[e] == '#') --e;
  if (e == pos) e = want; // 极端长字符/连续 #，保证仍能推进
  return e;
}

// 每次只输出一小段：一个 ##...## 口令，或不超过 MP_BLE_TYPE_SLICE_BYTES 的普通 UTF-8 段。
// 由 loop() 反复调用，段间可上报真实打字进度、响应 CANCEL，且不会被 onWrite 回调插入命令。
bool mp_process_text_segment(const uint8_t* d, size_t n, size_t& pos) {
  size_t i = pos, tagEnd = 0;
  char tag[25] = {0};
  bool hasTag = false;
  while (i < n) {
    if (i + 2 <= n && d[i] == '#' && d[i + 1] == '#') {
      size_t j = i + 2;
      while (j + 1 < n && !(d[j] == '#' && d[j + 1] == '#')) ++j;
      if (j + 1 < n) {
        const size_t tagLen = j - i + 2;
        if (tagLen <= 24) {
          memcpy(tag, d + i, tagLen);
          if (mp_is_allowed_tag(tag)) { hasTag = true; tagEnd = j + 2; break; }
          memset(tag, 0, sizeof(tag));
        }
      }
    }
    ++i;
  }

  // 口令已在本片范围内：先输出前面的普通段，再注入口令
  if (hasTag && i - pos <= MP_BLE_TYPE_SLICE_BYTES) {
    bool ok = true;
    if (i > pos) ok = mp_port_type_utf8(d + pos, i - pos);
    if (ok) ok = mp_inject_tag(tag);
    pos = tagEnd;
    return ok;
  }

  size_t want = pos + MP_BLE_TYPE_SLICE_BYTES;
  const size_t limit = hasTag ? i : n;
  if (want > limit) want = limit;
  const size_t end = mp_slice_end(d, n, pos, want);
  const size_t len = end - pos;
  pos = end;
  return len ? mp_port_type_utf8(d + end - len, len) : true;
}

void mp_finalize(uint16_t conn, MpPeer& p, uint32_t crc) {
  const size_t n = p.buf.size();
  if (n != p.total || mp_crc32(p.buf.data(), n) != crc) {
    mp_status(conn, MP_S_CRC, 0, 0);
    mp_reset(p);
    return;
  }
  if (mp_queue_size() >= 3) { mp_status(conn, MP_S_BUSY, 0, 0); mp_reset(p); return; }
  MpJob job;
  job.conn = conn; job.kind = MP_JOB_TEXT;
  job.op = 0; job.arg = 0; job.mode = p.mode;
  job.buf.swap(p.buf); // 交给 loop() 里的 mp_ble_service_loop() 打字
  mp_queue_push(std::move(job));
  // 已完整接收并排队；progress=DONE 要留到真正打完字再发，小程序才能显示真实进度
  mp_status(conn, MP_S_OK, 0, MP_STATUS_F_INTERNAL);
  mp_reset(p);
}

void mp_cmd(uint16_t conn, uint8_t op, uint8_t arg) {
  // CANCEL / GET_STATUS 不碰 Keyboard，可在 onWrite 回调里立即执行
  if (op == MP_CMD_CANCEL) {
    mp_reset(g_peers[conn]);
    mp_queue_clear();
    // 有正在执行的任务时打断点，让 loop() 在段间中止；空闲时无需残留取消标记
    g_cancel = g_activeValid;
    mp_status(conn, MP_S_OK, 0, 0);
    return;
  }
  if (op == MP_CMD_GET_STATUS) {
    uint16_t prog = 0;
    if (g_activeValid && !g_active.buf.empty())
      prog = (uint16_t)((uint64_t)g_activePos * MP_PROGRESS_DONE / g_active.buf.size());
    mp_status(conn, MP_S_OK, prog, (uint16_t)(g_cur_mode | (mp_busy() ? 0x1000 : 0)));
    return;
  }

  const bool queued = (op >= MP_CMD_MODE_GBK && op <= MP_CMD_MODE_RAWASCII) ||
                      op == MP_CMD_WIN_SPACE || op == MP_CMD_SHIFT_TOGGLE ||
                      op == MP_CMD_SET_CONFIG || op == MP_CMD_READ_ACTIVATION;
  if (!queued) { mp_status(conn, MP_S_BAD_FRAME, 0, 0); return; }
  // 打字/排队中不再静默插入命令：明确回 BUSY，由小程序提示用户等待或取消
  if (mp_busy() || mp_queue_size() >= 3) { mp_status(conn, MP_S_BUSY, 0, 0); return; }
  MpJob job;
  job.conn = conn; job.kind = MP_JOB_CMD;
  job.op = op; job.arg = arg; job.mode = MP_MODE_KEEP;
  mp_queue_push(std::move(job)); // 执行完由 loop() 回 STATUS，sendCmd() 才返回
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
    case MP_T_CMD:
      // 首次激活：鉴权前唯一允许的命令，读取设备自生成的 dev_id + dev_secret
      if (n >= 1 && pl[0] == MP_CMD_READ_ACTIVATION) {
        mp_cmd(conn, pl[0], n > 1 ? pl[1] : 0);
        return;
      }
      break;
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
      // 模式不在这里切：交给 loop() 在打字任务开始时应用，避免 onWrite 回调改 config().mode / 写 NVS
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
#if MP_BLE_DISABLE_SYSTEM_PAIRING
  (void)conn_handle; // 纯小程序量产模式：不排延迟配对任务
#else
  g_secDue[conn_handle] = MP_MILLIS() + MP_BLE_SECURITY_DELAY_MS;
#endif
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
  // 手机断开后不再继续往电脑打字，也清掉还没开始的任务
  mp_queue_clear();
  g_cancel = g_activeValid;
  // 会话级配置不残留：最后一个连接断开时把内存态恢复为 NVS 默认（只读）
  if (g_peers.empty()) mp_port_reset_mode_runtime();
}

void mp_ble_service_loop(void) {
  const uint32_t now = MP_MILLIS();

  // 所有碰 Keyboard / config().mode 的动作都在 loop() 里串行执行，每轮只走一步
  if (!g_activeValid) {
    MpJob job;
    if (mp_queue_pop(job)) {
      g_active = std::move(job);
      g_activePos = 0;
      g_activeValid = true;
      if (g_active.kind == MP_JOB_TEXT) {
        if (g_active.mode != MP_MODE_KEEP && !mp_inject_mode(g_active.mode)) {
          mp_status(g_active.conn, MP_S_UNSUP_MODE, 0, 0);
          g_activeValid = false;
          g_active.buf.clear();
        } else if (MP_BLE_TYPE_WARMUP_MS > 0) {
          // 打字前给 Windows 留出切输入法 / NumLock / 焦点窗口生效的时间
          MP_DELAY(MP_BLE_TYPE_WARMUP_MS);
        }
      }
    }
  }

  if (g_activeValid) {
    if (g_cancel) {
      g_cancel = false;
      mp_status(g_active.conn, MP_S_CANCELED, 0, 0);
      g_activeValid = false;
      g_active.buf.clear();
    } else if (g_active.kind == MP_JOB_TEXT) {
      const size_t n = g_active.buf.size();
      const bool ok = mp_process_text_segment(g_active.buf.data(), n, g_activePos);
      if (!ok || g_activePos >= n) {
        mp_status(g_active.conn, ok ? MP_S_OK : MP_S_ENGINE,
                  MP_PROGRESS_DONE, (uint16_t)(n & 0xFFFF));
        if (!ok) MP_LOGI("[mp_ble] conn=%u output engine failed\n", (unsigned)g_active.conn);
        g_activeValid = false;
        g_active.buf.clear();
      } else {
        const uint16_t prog = (uint16_t)((uint64_t)g_activePos * (MP_PROGRESS_DONE - 1) / n);
        mp_status(g_active.conn, MP_S_OK, prog, MP_STATUS_F_INTERNAL);
      }
    } else { // MP_JOB_CMD
      uint8_t code = MP_S_BAD_FRAME;
      bool reply = true;
      if (g_active.op >= MP_CMD_MODE_GBK && g_active.op <= MP_CMD_MODE_RAWASCII) {
        code = mp_inject_mode((uint8_t)g_active.op) ? MP_S_OK : MP_S_UNSUP_MODE;
      } else if (g_active.op == MP_CMD_WIN_SPACE) {
        // 优先直接发 HID report；没有该 hook 时下发 ##K:WINSPACE## 口令（无换行）
        code = (mp_port_win_space() || mp_inject_tag(MP_BLE_WIN_SPACE_TAG))
                 ? MP_S_OK : MP_S_ENGINE;
      } else if (g_active.op == MP_CMD_SHIFT_TOGGLE) {
        code = mp_port_shift_toggle() ? MP_S_OK : MP_S_ENGINE;
      } else if (g_active.op == MP_CMD_SET_CONFIG) {
        // 会话级配置：只改 config() 内存态，绝不写 NVS；账号侧才是配置的主副本
        const uint8_t m = g_active.arg & MP_CFG_ARG_MODE_MASK;
        const bool safe = (g_active.arg & MP_CFG_ARG_SAFEASCII) != 0;
        code = mp_port_apply_mode_runtime(m, safe) ? MP_S_OK : MP_S_UNSUP_MODE;
        if (code == MP_S_OK) g_cur_mode = m;
      } else if (g_active.op == MP_CMD_READ_ACTIVATION) {
        // 激活凭证 49B = dev_id(17 = "NWXZS" + 12 hex) + dev_secret(32)；按已协商 MTU 分片。
        // MTU=185 时一帧发完，避免连续 notify 在 WRITE_NR 无流控下丢帧；
        // MTU=23 时退化为 3B 头 + 11B/帧，并在帧间留间隔。
        uint8_t id[17] = {0}, secret[32] = {0};
        if (!mp_port_device_identity(id, secret)) {
          code = MP_S_ENGINE;
        } else {
          uint8_t all[49];
          memcpy(all, id, 17);
          memcpy(all + 17, secret, 32);
          auto pit = g_peers.find(g_active.conn);
          const size_t mtu = (pit != g_peers.end() && pit->second.mtu > 23)
                           ? (size_t)pit->second.mtu : 23;
          // mp_notify 限制 MP_HDR_LEN + payload <= mtu-3，payload 还要占 3B 分片头
          size_t chunk = (mtu > 3 + MP_HDR_LEN + 3)
                       ? (mtu - 3 - MP_HDR_LEN - 3) : 11;
          if (chunk > sizeof(all)) chunk = sizeof(all);
          const uint8_t total = (uint8_t)((sizeof(all) + chunk - 1) / chunk);
          for (uint8_t s = 0; s < total; ++s) {
            const size_t off = (size_t)s * chunk;
            const size_t len = (sizeof(all) - off < chunk) ? (sizeof(all) - off) : chunk;
            uint8_t pl[52] = {0}; // 3B 头 + 最多 49B 凭证
            pl[0] = s; pl[1] = total; pl[2] = (uint8_t)len;
            memcpy(pl + 3, all + off, len);
            mp_notify(g_active.conn, MP_N_ACTIVATION, s, pl, 3 + len);
            if (s + 1 < total) MP_DELAY(20);
          }
          code = MP_S_OK;
          reply = false; // 小程序用 'activation' waiter，不回 STATUS 以免占用 status waiter
        }
      }
      if (reply) mp_status(g_active.conn, code, 0, 0);
      g_activeValid = false;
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
#if !MP_BLE_DISABLE_SYSTEM_PAIRING
    NimBLEDevice::startSecurity(h);
#else
    MP_LOGI("[mp_ble] conn=%u system pairing disabled\n", (unsigned)h);
#endif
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
