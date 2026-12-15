// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <arpa/inet.h>
#include <ctype.h>
#include <netinet/in.h>

#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

namespace idroid::dns {

constexpr uint8_t kBridgeVersion = 1;
constexpr uint8_t kBridgeAny = 0;
constexpr uint8_t kBridgeV4 = 4;
constexpr uint8_t kBridgeV6 = 6;
constexpr uint8_t kBridgeOk = 0;
constexpr uint8_t kBridgeNotFound = 1;
constexpr size_t kBridgeMaxAddrs = 16;

constexpr uint64_t kPositiveTtlMs = 30000;
constexpr uint64_t kNegativeTtlMs = 2000;
constexpr size_t kMaxCacheEntries = 256;

// Normalizes a hostname for cache lookup (lowercase, strips trailing root dot).
inline std::string normalize_host(std::string_view name) {
  while (!name.empty() && name.back() == '.') name.remove_suffix(1);
  std::string out;
  out.reserve(name.size());
  for (unsigned char c : name) out.push_back(static_cast<char>(tolower(c)));
  return out;
}

// Skips an RFC 1035 wire name (compressed or uncompressed) in `buf[0..blen)`.
// Returns `blen + 1` on truncation, compression loops, or reserved label types (0x40/0x80).
inline size_t skip_name(const uint8_t* buf, size_t blen, size_t off) {
  for (int hops = 0; hops < 64 && off < blen; ++hops) {
    uint8_t b = buf[off];
    if (b == 0) return off + 1;
    if ((b & 0xc0) == 0xc0) return (off + 2 <= blen) ? off + 2 : blen + 1;
    if ((b & 0xc0) != 0) return blen + 1;
    off += 1u + b;
  }
  return blen + 1;
}

// Encodes an RFC 1035 query packet for QTYPE=1 (AF_INET) or QTYPE=28 (AF_INET6).
// Returns total packet byte length, or 0 if host/family/capacity is invalid.
inline size_t build_query(int family, std::string_view host_in, uint16_t txid, uint8_t* pkt, size_t cap) {
  uint16_t qtype = family == AF_INET ? 1 : family == AF_INET6 ? 28 : 0;
  if (!qtype || !pkt || cap < 18) return 0;
  while (!host_in.empty() && host_in.back() == '.') host_in.remove_suffix(1);
  if (host_in.empty() || host_in.size() > 253) return 0;

  memset(pkt, 0, 12);
  pkt[0] = static_cast<uint8_t>(txid >> 8);
  pkt[1] = static_cast<uint8_t>(txid & 0xff);
  pkt[2] = 0x01;  // RD = 1
  pkt[5] = 0x01;  // QDCOUNT = 1

  size_t qlen = 12;
  size_t pos = 0;
  while (pos < host_in.size()) {
    size_t dot = host_in.find('.', pos);
    size_t end = dot == std::string_view::npos ? host_in.size() : dot;
    size_t l = end - pos;
    if (l == 0) {
      if (dot == std::string_view::npos) break;
      pos = end + 1;
      continue;
    }
    if (l > 63 || qlen + 1 + l + 5 > cap) return 0;
    pkt[qlen++] = static_cast<uint8_t>(l);
    memcpy(pkt + qlen, host_in.data() + pos, l);
    qlen += l;
    if (dot == std::string_view::npos) break;
    pos = end + 1;
  }
  if (qlen == 12 || qlen + 5 > cap) return 0;
  pkt[qlen++] = 0;
  pkt[qlen++] = static_cast<uint8_t>(qtype >> 8);
  pkt[qlen++] = static_cast<uint8_t>(qtype & 0xff);
  pkt[qlen++] = 0;
  pkt[qlen++] = 1;  // QCLASS = IN
  return qlen;
}

inline bool question_matches(const uint8_t* resp, size_t rlen, const uint8_t* pkt, size_t qlen) {
  if (rlen < qlen || qlen < 17) return false;
  size_t off = 12;
  while (off < qlen - 4) {
    uint8_t lbl = pkt[off];
    if (resp[off] != lbl) return false;
    ++off;
    if (lbl == 0) break;
    if (off + lbl > qlen - 4) return false;
    for (uint8_t k = 0; k < lbl; ++k) {
      if (tolower(static_cast<unsigned char>(resp[off + k])) !=
          tolower(static_cast<unsigned char>(pkt[off + k])))
        return false;
    }
    off += lbl;
  }
  return off == qlen - 4 && memcmp(resp + off, pkt + off, 4) == 0;
}

// Parses an RFC 1035 DNS UDP reply into `out` (4-byte IPv4 or 16-byte IPv6 entries).
// Returns true if the packet is a well-formed authoritative NOERROR or NXDOMAIN answer
// matching `pkt` (allowing callers to terminate failover loops early).
inline bool parse_response(const uint8_t* resp, size_t rlen, const uint8_t* pkt, size_t qlen,
                           int family, uint8_t* out, size_t cap, size_t* out_len) {
  *out_len = 0;
  uint16_t want_type = family == AF_INET ? 1 : family == AF_INET6 ? 28 : 0;
  size_t addr_size = family == AF_INET ? 4 : family == AF_INET6 ? 16 : 0;
  if (!want_type || !addr_size || rlen < 12) return false;
  if (resp[0] != pkt[0] || resp[1] != pkt[1]) return false;
  if ((resp[2] & 0x80) == 0) return false;   // QR must be 1
  if ((resp[2] & 0x78) != 0) return false;   // OPCODE must be 0
  if ((resp[2] & 0x02) != 0) return false;   // TC truncated
  uint8_t rcode = resp[3] & 0x0f;
  if (rcode == 3) {
    // NXDOMAIN for matching question: definitive empty answer.
    return question_matches(resp, rlen, pkt, qlen);
  }
  if (rcode != 0) return false;
  uint16_t qd = static_cast<uint16_t>((resp[4] << 8) | resp[5]);
  uint16_t an = static_cast<uint16_t>((resp[6] << 8) | resp[7]);
  if (qd != 1 || !question_matches(resp, rlen, pkt, qlen)) return false;

  size_t off = qlen;
  for (uint16_t i = 0; i < an && off < rlen && *out_len + addr_size <= cap; ++i) {
    off = skip_name(resp, rlen, off);
    if (off + 10 > rlen) break;
    uint16_t rtype = static_cast<uint16_t>((resp[off] << 8) | resp[off + 1]);
    uint16_t rclass = static_cast<uint16_t>((resp[off + 2] << 8) | resp[off + 3]);
    uint16_t rdlen = static_cast<uint16_t>((resp[off + 8] << 8) | resp[off + 9]);
    off += 10;
    if (off + rdlen > rlen) break;
    if (rtype == want_type && rclass == 1 && rdlen == addr_size) {
      memcpy(out + *out_len, resp + off, addr_size);
      *out_len += addr_size;
    }
    off += rdlen;
  }
  return true;
}

// Encodes a binary dns.sock request: [ver=1, family, host_len_hi, host_len_lo, host...].
inline size_t encode_bridge_request(uint8_t family, std::string_view host, uint8_t* out, size_t cap) {
  if (!out || (family != kBridgeAny && family != kBridgeV4 && family != kBridgeV6)) return 0;
  if (host.empty() || host.size() > 254 || 4 + host.size() > cap) return 0;
  out[0] = kBridgeVersion;
  out[1] = family;
  out[2] = static_cast<uint8_t>((host.size() >> 8) & 0xff);
  out[3] = static_cast<uint8_t>(host.size() & 0xff);
  memcpy(out + 4, host.data(), host.size());
  return 4 + host.size();
}

// Parses a validated dns.sock response payload after its 4-byte header [ver, status, n4, n6].
inline bool decode_bridge_response(const uint8_t hdr[4], const uint8_t* payload, size_t payload_len,
                                   uint8_t* out_v4, size_t cap_v4, size_t* len_v4,
                                   uint8_t* out_v6, size_t cap_v6, size_t* len_v6) {
  *len_v4 = 0;
  *len_v6 = 0;
  if (hdr[0] != kBridgeVersion) return false;
  uint8_t n4 = hdr[2];
  uint8_t n6 = hdr[3];
  if (n4 > kBridgeMaxAddrs || n6 > kBridgeMaxAddrs) return false;
  size_t need = static_cast<size_t>(n4) * 4 + static_cast<size_t>(n6) * 16;
  if (payload_len < need) return false;
  if (out_v4 && cap_v4 >= 4 && n4) {
    size_t fit4 = std::min<size_t>(n4, cap_v4 / 4);
    memcpy(out_v4, payload, fit4 * 4);
    *len_v4 = fit4 * 4;
  }
  if (out_v6 && cap_v6 >= 16 && n6) {
    size_t fit6 = std::min<size_t>(n6, cap_v6 / 16);
    memcpy(out_v6, payload + static_cast<size_t>(n4) * 4, fit6 * 16);
    *len_v6 = fit6 * 16;
  }
  return hdr[1] == kBridgeOk || hdr[1] == kBridgeNotFound;
}

// Thread-safe bounded TTL cache with O(1) epoch invalidation on network changes.
class DnsCache {
 public:
  void bump_epoch() {
    std::lock_guard<std::mutex> lock(mu_);
    ++epoch_;
  }

  uint64_t epoch() const {
    std::lock_guard<std::mutex> lock(mu_);
    return epoch_;
  }

  bool lookup(int family, std::string_view host, uint64_t now_ms,
              uint8_t* out, size_t cap, size_t* out_len) {
    *out_len = 0;
    std::string key = normalize_host(host);
    if (key.empty()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    ++use_tick_;
    for (auto& e : entries_) {
      if (!e.used || e.epoch != epoch_ || e.family != family || e.host != key) continue;
      if (now_ms >= e.expires_ms) {
        e.used = false;
        return false;
      }
      e.last_used = use_tick_;
      size_t unit = family == AF_INET ? 4 : 16;
      size_t fit = (cap / unit) * unit;
      size_t copy = std::min<size_t>(e.len, fit);
      if (copy && out) memcpy(out, e.addrs, copy);
      *out_len = copy;
      return true;
    }
    return false;
  }

  void store(int family, std::string_view host, uint64_t now_ms, const uint8_t* data, size_t len) {
    if (family != AF_INET && family != AF_INET6) return;
    std::string key = normalize_host(host);
    if (key.empty() || key.size() > 253) return;
    size_t copy = std::min<size_t>(len, sizeof(Entry::addrs));
    uint64_t ttl = copy ? kPositiveTtlMs : kNegativeTtlMs;

    std::lock_guard<std::mutex> lock(mu_);
    ++use_tick_;
    Entry* slot = nullptr;
    for (auto& e : entries_) {
      if (e.used && e.epoch == epoch_ && e.family == family && e.host == key) {
        slot = &e;
        break;
      }
      if (!e.used || e.epoch != epoch_ || now_ms >= e.expires_ms) {
        if (!slot) slot = &e;
      }
    }
    if (!slot) {
      slot = &entries_[0];
      for (auto& e : entries_) {
        if (e.last_used < slot->last_used) slot = &e;
      }
    }
    slot->used = true;
    slot->family = family;
    slot->epoch = epoch_;
    slot->expires_ms = now_ms + ttl;
    slot->last_used = use_tick_;
    slot->host = std::move(key);
    slot->len = static_cast<uint16_t>(copy);
    if (copy && data) memcpy(slot->addrs, data, copy);
  }

 private:
  struct Entry {
    bool used = false;
    int family = 0;
    uint16_t len = 0;
    uint64_t epoch = 0;
    uint64_t expires_ms = 0;
    uint64_t last_used = 0;
    std::string host;
    uint8_t addrs[kBridgeMaxAddrs * 16]{};
  };

  mutable std::mutex mu_;
  uint64_t epoch_ = 1;
  uint64_t use_tick_ = 0;
  Entry entries_[kMaxCacheEntries]{};
};

}  // namespace idroid::dns
