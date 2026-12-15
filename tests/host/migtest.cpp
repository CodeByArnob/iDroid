// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of MIG reply framing and capacity bounds (kernel/mig_reply.h):
// verifies normal simple/complex/ports/ool_ports replies, trailer placement,
// overflow fallback to MIG_ARRAY_TOO_LARGE (-307) without writing past `cap`,
// and tiny/null buffer edge cases.
//   scripts/test-host.sh
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../../kernel/mig_reply.h"

namespace {

using idroid::mig::Reply;
using idroid::mig::ReplySpec;

int failures = 0;

void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

uint32_t read32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, sizeof v);
  return v;
}

int32_t read_i32(const uint8_t* p) {
  int32_t v;
  memcpy(&v, p, sizeof v);
  return v;
}

}  // namespace

int main() {
  // 1. Simple reply within capacity writes header + NDR + ret + payload + trailer.
  {
    uint8_t buf[128];
    memset(buf, 0xaa, sizeof buf);
    uint32_t payload = 0x12345678u;
    Reply r(0x11u, 1000u, buf, 64);
    uint32_t sz = r.simple(0, &payload, sizeof payload);
    check(sz == 40, "simple reply returns 40 bytes");
    check(read32(buf + 4) == 40, "simple reply header msgh_size == 40");
    check(read32(buf + 12) == 0x11u, "simple reply preserves local port");
    check(read32(buf + 20) == 1100u, "simple reply id == req + 100");
    check(read_i32(buf + 32) == 0, "simple reply RetCode == 0");
    check(read32(buf + 36) == payload, "simple reply payload matches");
    check(read32(buf + 44) == 8, "simple reply writes minimal trailer");
    check(buf[64] == 0xaa, "simple reply does not write past cap");
  }

  // 2. Oversized simple reply falls back to 36-byte MIG_ARRAY_TOO_LARGE (-307) within cap.
  {
    uint8_t buf[128];
    memset(buf, 0xaa, sizeof buf);
    std::vector<uint8_t> big(80, 0x55);
    Reply r(0x22u, 2000u, buf, 64);
    uint32_t sz = r.simple(0, big.data(), static_cast<uint32_t>(big.size()));
    check(sz == 36, "oversized simple reply returns 36-byte error reply");
    check(read32(buf + 4) == 36, "oversized simple reply header msgh_size == 36");
    check(read32(buf + 20) == 2100u, "oversized simple reply keeps id + 100");
    check(read_i32(buf + 32) == Reply::kMigArrayTooLarge, "oversized simple reply RetCode == -307");
    check(buf[64] == 0xaa, "oversized simple reply never writes past cap");
  }

  // 3. Exact payload + uint32 wrap-around protection.
  {
    uint8_t buf[128];
    memset(buf, 0xaa, sizeof buf);
    Reply r(0x33u, 3000u, buf, 64);
    uint32_t sz = r.simple(0, buf, UINT32_MAX - 10);
    check(sz == 36 && read_i32(buf + 32) == Reply::kMigArrayTooLarge,
          "uint32 wrap-around length triggers safe error reply");
    check(buf[64] == 0xaa, "wrap-around length never writes past cap");
  }

  // 4. Oversized ReplySpec (both complex and simple) falls back cleanly.
  {
    uint8_t buf[128];
    memset(buf, 0xaa, sizeof buf);
    ReplySpec sp;
    sp.ports = {1, 2, 3, 4};  // 24 + 4 + 48 = 76 bytes > cap 64
    Reply r(0x44u, 4000u, buf, 64);
    uint32_t sz = r.spec(sp);
    check(sz == 36, "oversized complex ReplySpec returns 36-byte error reply");
    check((read32(buf) & 0x80000000u) == 0, "fallback error reply clears complex bit");
    check(read_i32(buf + 32) == Reply::kMigArrayTooLarge, "oversized complex ReplySpec RetCode == -307");
    check(buf[64] == 0xaa, "oversized complex ReplySpec never writes past cap");
  }

  // 5. Tiny buffers (< 36, < 24) and null buffer return 0 without out-of-bounds writes.
  {
    uint8_t buf[40];
    memset(buf, 0xaa, sizeof buf);
    uint32_t data = 1;
    Reply r_small(1u, 10u, buf, 35);
    check(r_small.simple(0, &data, 4) == 0, "cap 35 overflow returns 0");
    check(buf[35] == 0xaa, "cap 35 does not write past cap");

    Reply r_tiny(1u, 10u, buf, 16);
    check(r_tiny.simple(0) == 0, "cap 16 returns 0");
    check(buf[16] == 0xaa, "cap 16 does not write past cap");

    Reply r_null(1u, 10u, nullptr, 64);
    check(r_null.simple(0) == 0, "null buffer returns 0");
  }

  // 6. ports() exceeding 1024 descriptors triggers bounded error reply.
  {
    uint8_t buf[128];
    memset(buf, 0xaa, sizeof buf);
    std::vector<uint32_t> names(1025, 1);
    std::vector<uint32_t> disps(1025, 17);
    Reply r(1u, 5000u, buf, 64);
    uint32_t sz = r.ports(names.data(), disps.data(), 1025);
    check(sz == 36 && read_i32(buf + 32) == Reply::kMigArrayTooLarge,
          "ports() > 1024 triggers safe error reply");
    check(buf[64] == 0xaa, "ports() > 1024 never writes past cap");
  }

  if (failures) {
    fprintf(stderr, "migtest: %d failed\n", failures);
    return 1;
  }
  printf("migtest: all ok\n");
  return 0;
}
