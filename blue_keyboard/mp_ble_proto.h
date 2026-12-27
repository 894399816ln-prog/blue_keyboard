// mp_ble_proto.h —— 微信小程序专用 BLE Service 的线协议（固件 / 小程序共用同一常量表）
// 与 miniprogram/utils/ble/protocol.js 一一对应，修改时必须两侧同步。
#ifndef MP_BLE_PROTO_H
#define MP_BLE_PROTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- UUID（标准 128bit 字符串形式；NimBLE 内部负责转成 LE 字节序）----
#define MP_NUS_SRV_UUID  "6E400001-B5A3-F393-E0A9-E50E24DCCA9E" // 原有 BluKeyborg 链路，保留
#define MP_SRV_UUID      "7A4B0000-1C2D-4E3F-8A90-6B5C4D3E2F10" // 新增：小程序 Service
#define MP_CHR_RX_UUID   "7A4B0001-1C2D-4E3F-8A90-6B5C4D3E2F10" // WRITE / WRITE_NR
#define MP_CHR_TX_UUID   "7A4B0002-1C2D-4E3F-8A90-6B5C4D3E2F10" // NOTIFY

// ---- 帧头：6 字节，一帧 = 一次 ATT Write / 一次 Notify ----
// [0] magic [1] ver [2] type [3] flags [4..5] seq(uint16 LE)
#define MP_MAGIC        0xA7
#define MP_VER           0x01
#define MP_HDR_LEN       6
#define MP_FLAG_MORE     0x01 // 预留：跨帧续传
#define MP_FLAG_AUTHED   0x02 // 预留：设备 -> 小程序

// APP -> DEVICE
#define MP_T_AUTH        0x01 // payload: HMAC-SHA256(...)[0:12]
#define MP_T_HELLO_REQ   0x02 // payload: 空，请求重发 HELLO（换 nonce）
#define MP_T_TEXT_BEGIN  0x10 // payload: total(4) chunkCount(2) crc32(4) mode(1) = 11B
#define MP_T_TEXT_CHUNK  0x11 // payload: UTF-8 分片，seq 从 1 递增
#define MP_T_TEXT_END    0x12 // payload: crc32(4)，可选，强制提交
#define MP_T_CMD         0x20 // payload: opcode(1) arg(1)
#define MP_T_PING        0x30

// DEVICE -> APP（NOTIFY，长度必须 <= peer_mtu-3）
#define MP_N_HELLO       0x81 // payload: caps(1) flags(1) mtu(2) mode(1) maxKB(1) nonce(8) = 14B
#define MP_N_STATUS      0x82 // payload: code(1) progress(2) detail(2) = 5B
#define MP_N_ACTIVATION  0x85 // 激活凭证分帧: seq(1) total(1) len(1) data(<=11)
#define MP_N_ACK         0x83 // payload: type(1) seq(2) code(1) = 4B
#define MP_N_PONG        0x84

// HELLO flags
#define MP_HELLO_F_AUTH_REQUIRED 0x01
#define MP_HELLO_F_MP_SERVICE    0x02
#define MP_HELLO_F_WRITE_NR      0x04
#define MP_HELLO_F_PASSCODE      0x08 // 轻量口令模式（未配置 AppKey 时），AUTH payload = 口令 UTF-8

// CMD opcode
#define MP_CMD_MODE_GBK       0x01
#define MP_CMD_MODE_WINDEC     0x02
#define MP_CMD_MODE_SAFEASCII  0x03
#define MP_CMD_MODE_RAWASCII   0x04
#define MP_CMD_WIN_SPACE       0x10
#define MP_CMD_CANCEL          0x11
#define MP_CMD_GET_STATUS      0x12
#define MP_CMD_SHIFT_TOGGLE    0x13 // 点按 Shift：手动切微软拼音/搜狗的 中/英，固件不判断当前状态
#define MP_CMD_SET_CONFIG      0x14 // arg: bit0-1=mode(0=不改,1=GBK,2=WINDEC), bit2=safeAscii；只改内存态，不写 NVS
#define MP_CMD_READ_ACTIVATION 0x15 // 鉴权前可读：返回设备自生成的 dev_id + dev_secret（首次激活登记云端）

#define MP_CFG_ARG_MODE_MASK   0x03
#define MP_CFG_ARG_SAFEASCII   0x04

// mode（与 CMD 低四位对齐，0 = 不改动当前模式）
#define MP_MODE_KEEP       0x00
#define MP_MODE_GBK        0x01
#define MP_MODE_WINDEC     0x02
#define MP_MODE_SAFEASCII  0x03
#define MP_MODE_RAWASCII   0x04

// STATUS code
#define MP_S_OK           0x00
#define MP_S_BUSY         0x01
#define MP_S_AUTH         0x02 // 需要鉴权 / 鉴权失败
#define MP_S_BAD_FRAME    0x03
#define MP_S_TOO_LONG     0x04
#define MP_S_TIMEOUT      0x05 // detail = 期望的下一个 seq
#define MP_S_CRC          0x06
#define MP_S_UNSUP_MODE   0x07
#define MP_S_UTF8         0x08
#define MP_S_ENGINE       0x09
#define MP_S_CANCELED     0x0A // CANCEL 打断当前打字任务

#define MP_PROGRESS_DONE  10000
// STATUS.detail 高位：这是固件主动上报的排队/打字进度，不是对某个 CMD 的应答
#define MP_STATUS_F_INTERNAL 0x8000

static inline uint16_t mp_rd16(const uint8_t* p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static inline uint32_t mp_rd32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void mp_wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void mp_wr32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

// CRC32 (IEEE 802.3, poly 0xEDB88320)，小程序侧 crc32() 必须完全一致
static inline uint32_t mp_crc32(const uint8_t* d, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= d[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1u)));
  }
  return c ^ 0xFFFFFFFFu;
}

// 组帧：out 至少 MP_HDR_LEN + n 字节，返回总长度
static inline int mp_frame_make(uint8_t type, uint16_t seq, uint8_t flags,
                               const uint8_t* payload, size_t n,
                               uint8_t* out, size_t cap) {
  if (!out || cap < (size_t)MP_HDR_LEN + n) return -1;
  out[0] = MP_MAGIC; out[1] = MP_VER; out[2] = type; out[3] = flags;
  mp_wr16(out + 4, seq);
  if (payload && n) for (size_t i = 0; i < n; ++i) out[MP_HDR_LEN + i] = payload[i];
  return (int)(MP_HDR_LEN + n);
}

// HMAC 的域分隔前缀（与 hmac.js 中 AUTH_DOMAIN 一致）
#define MP_AUTH_DOMAIN "BKMP-AUTH-v1" // 12 字节，无 NUL
#define MP_AUTH_NONCE_LEN 8
#define MP_AUTH_TAG_LEN   12          // HMAC-SHA256 截断到 96bit，保证 MTU=23 时单帧可发

#ifdef __cplusplus
}
#endif
#endif // MP_BLE_PROTO_H
