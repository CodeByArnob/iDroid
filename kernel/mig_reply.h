// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace idroid::mig {

// A reply other modules describe: simple (ret + payload) when ret != 0 or there are no
// descriptors; otherwise complex (port descriptors, then an OOL descriptor, then NDR +
// payload when the payload is not empty).
struct ReplySpec {
  int32_t ret = 0;
  std::vector<uint32_t> ports;     // names in the caller's space
  uint32_t port_disposition = 17;  // MOVE_SEND
  uint64_t reply_notifier = 0;     // initial notifier right for the reply's first port descriptor
  const void* ool = nullptr;
  uint32_t ool_len = 0;
  bool has_ool = false;
  std::vector<uint8_t> payload;
  void u32(uint32_t v) { append(&v, 4); }
  void u64(uint64_t v) { append(&v, 8); }
  void append(const void* p, size_t n) {
    auto* b = static_cast<const uint8_t*>(p);
    payload.insert(payload.end(), b, b + n);
  }
  void pad() { while (payload.size() & 3) payload.push_back(0); }
  // MIG c_string[*:N] / array[*:N] of char outputs.
  void cstr(const char* s, size_t n) { u32(0); u32(static_cast<uint32_t>(n)); append(s, n); pad(); }
  void inband(const void* p, uint32_t n) { u32(n); append(p, n); pad(); }
};

// Reply writer. Simple: header, NDR, RetCode, data. Complex: header, descriptor count,
// descriptors, NDR, data (no RetCode). Always keeps written bytes and returned size <= cap.
class Reply {
 public:
  static constexpr int32_t kMigArrayTooLarge = -307;

  Reply(uint32_t local, uint32_t id, uint8_t* out, uint32_t cap)
      : local_(local), id_(id), out_(out), cap_(cap) {}

  template <typename Req>
  Reply(const Req& rq, uint8_t* out, uint32_t cap)
      : Reply(rq.local, rq.id, out, cap) {}

  // Simple reply carrying ret and the given payload.
  uint32_t simple(int32_t ret, const void* data = nullptr, uint32_t len = 0) {
    header(false);
    put_ndr();
    put(&ret, 4);
    if (len) put(data, len);
    return finish();
  }

  // Complex reply with one OOL ports descriptor (names in this task, disposition) and
  // payload after the NDR record.
  uint32_t ool_ports(const uint32_t* names, uint32_t count, uint32_t disposition, const void* data,
                     uint32_t len) {
    header(true);
    uint32_t one = 1;
    put(&one, 4);
    uint64_t addr = reinterpret_cast<uint64_t>(names);
    uint8_t d[16] = {};
    memcpy(d, &addr, 8);
    d[8] = 0;   // deallocate
    d[9] = 1;   // copy: virtual copy
    d[10] = static_cast<uint8_t>(disposition);
    d[11] = 2;  // MACH_MSG_OOL_PORTS_DESCRIPTOR
    memcpy(d + 12, &count, 4);
    put(d, 16);
    put_ndr();
    if (len) put(data, len);
    return finish();
  }

  uint32_t spec(const ReplySpec& sp) {
    bool complex = sp.ret == 0 && (!sp.ports.empty() || sp.has_ool);
    if (!complex) {
      if (sp.payload.size() > cap_) return overflow_reply();
      return simple(sp.ret, sp.payload.data(), static_cast<uint32_t>(sp.payload.size()));
    }
    header(true);
    if (sp.ports.size() > 1024 || sp.payload.size() > cap_) {
      overflow_ = true;
      return finish();
    }
    uint32_t count = static_cast<uint32_t>(sp.ports.size()) + (sp.has_ool ? 1 : 0);
    put(&count, 4);
    for (uint32_t name : sp.ports) {
      uint32_t pad1 = 0, bits = (sp.port_disposition << 16);
      put(&name, 4);
      put(&pad1, 4);
      put(&bits, 4);
    }
    if (sp.has_ool) {
      uint64_t addr = reinterpret_cast<uint64_t>(sp.ool);
      uint8_t d[16] = {};
      memcpy(d, &addr, 8);
      d[9] = 0;   // physical copy
      d[11] = 1;  // MACH_MSG_OOL_DESCRIPTOR
      memcpy(d + 12, &sp.ool_len, 4);
      put(d, 16);
    }
    if (!sp.payload.empty()) {
      put_ndr();
      put(sp.payload.data(), static_cast<uint32_t>(sp.payload.size()));
    }
    return finish();
  }

  // Complex reply with port descriptors, then payload.
  uint32_t ports(const uint32_t* names, const uint32_t* dispositions, uint32_t n,
                 const void* data = nullptr, uint32_t len = 0) {
    header(true);
    if (n > 1024) {
      overflow_ = true;
      return finish();
    }
    put(&n, 4);
    for (uint32_t i = 0; i < n; ++i) {
      uint32_t name = names[i], pad1 = 0;
      uint32_t bits = (dispositions[i] << 16) | (kMachMsgPortDescriptor << 24);
      put(&name, 4);
      put(&pad1, 4);
      put(&bits, 4);
    }
    // MIG puts an NDR record after the descriptors only when inline data follows.
    if (len) {
      put_ndr();
      put(data, len);
    }
    return finish();
  }

 private:
  static constexpr uint32_t kMachMsghBitsComplex = 0x80000000u;
  static constexpr uint32_t kMachMsgTypeMoveSendOnce = 18;
  static constexpr uint32_t kMachMsgPortDescriptor = 0;

  void header(bool complex) {
    overflow_ = !out_ || cap_ < 24;
    size_ = overflow_ ? 0 : 24;
    complex_ = complex;
  }
  void put(const void* p, uint32_t n) {
    if (overflow_ || n > cap_ - size_) {
      overflow_ = true;
      return;
    }
    if (n) memcpy(out_ + size_, p, n);
    size_ += n;
  }
  void put_ndr() {
    static const uint8_t kNdr[8] = {0, 0, 0, 0, 1, 0, 0, 0};
    put(kNdr, 8);
  }
  uint32_t overflow_reply() {
    if (!out_ || cap_ < 36) return 0;
    return simple(kMigArrayTooLarge);
  }
  uint32_t finish() {
    if (overflow_) return overflow_reply();
    // Received header: remote = null, local = the reply port, id = request + 100.
    uint32_t bits = (kMachMsgTypeMoveSendOnce << 8) | (complex_ ? kMachMsghBitsComplex : 0);
    uint32_t h[6] = {bits, size_, 0, local_, 0, id_ + 100};
    memcpy(out_, h, 24);
    // Minimal trailer (format 0, size 8) after the message when room remains.
    uint32_t trailer[2] = {0, 8};
    if (cap_ - size_ >= 8) memcpy(out_ + size_, trailer, 8);
    return size_;
  }

  uint32_t local_;
  uint32_t id_;
  uint8_t* out_;
  uint32_t cap_;
  uint32_t size_ = 0;
  bool complex_ = false;
  bool overflow_ = false;
};

}  // namespace idroid::mig
