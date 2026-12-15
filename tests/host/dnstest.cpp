// SPDX-License-Identifier: GPL-3.0-or-later

// Host tests for DNS parsing, wire framing, and bounded TTL caching (kernel/dns_helpers.h):
// verifies RFC 1035 skip_name (including reserved 0x40/0x80 label rejection), A/AAAA query
// and reply parsing (NOERROR, NXDOMAIN, SERVFAIL, case-insensitive match), dns.sock binary
// framing, and DnsCache TTL/LRU/epoch invalidation.
//   scripts/test-host.sh
#include <arpa/inet.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../../kernel/dns_helpers.h"

namespace {

int failures = 0;

void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

}  // namespace

int main() {
  using namespace idroid::dns;

  // 1. skip_name validation including compression pointers and reserved label prefixes.
  {
    const uint8_t valid_uncomp[] = {3, 'w', 'w', 'w', 4, 't', 'e', 's', 't', 0, 0xaa};
    check(skip_name(valid_uncomp, sizeof valid_uncomp, 0) == 10, "skip_name uncompressed");

    const uint8_t valid_ptr[] = {0xc0, 0x0c, 0xbb};
    check(skip_name(valid_ptr, sizeof valid_ptr, 0) == 2, "skip_name compression pointer");

    const uint8_t trunc_ptr[] = {0xc0};
    check(skip_name(trunc_ptr, sizeof trunc_ptr, 0) > sizeof trunc_ptr, "skip_name rejects truncated pointer");

    const uint8_t reserved_edns[] = {0x41, 0x01, 0x00};
    check(skip_name(reserved_edns, sizeof reserved_edns, 0) > sizeof reserved_edns,
          "skip_name rejects 0x40 reserved label");

    const uint8_t reserved_80[] = {0x85, 0x01, 0x02, 0x03, 0x04, 0x05, 0x00};
    check(skip_name(reserved_80, sizeof reserved_80, 0) > sizeof reserved_80,
          "skip_name rejects 0x80 reserved label");
  }

  // 2. Build and parse A (IPv4) and AAAA (IPv6) responses.
  {
    uint8_t pkt[512]{};
    size_t qlen = build_query(AF_INET, "Example.COM.", 0x1234u, pkt, sizeof pkt);
    check(qlen == 29, "build_query A builds 29-byte packet");
    check(build_query(AF_INET, "", 1, pkt, sizeof pkt) == 0, "build_query rejects empty host");

    uint8_t resp[512]{};
    memcpy(resp, pkt, qlen);
    // Lowercase in response question to verify case-insensitive question match.
    for (size_t i = 12; i < qlen - 4; ++i)
      if (resp[i] >= 'A' && resp[i] <= 'Z') resp[i] = static_cast<uint8_t>(resp[i] + 32);
    resp[2] = 0x81;  // QR=1, RD=1
    resp[3] = 0x80;  // RA=1, NOERROR
    resp[7] = 2;     // ANCOUNT=2

    // RR 1: A record (93.184.216.34)
    size_t off = qlen;
    const uint8_t rr1[16] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 93, 184, 216, 34};
    memcpy(resp + off, rr1, sizeof rr1);
    off += sizeof rr1;
    // RR 2: AAAA record mixed in (must be ignored by AF_INET parser)
    const uint8_t rr2[12 + 16] = {0xc0, 12, 0, 28, 0, 1, 0, 0, 0, 60, 0, 16,
                                  0x26, 0x06, 0x28, 0x00, 0x02, 0x20, 0x00, 0x01,
                                  0x02, 0x48, 0x18, 0x93, 0x25, 0xc8, 0x19, 0x46};
    memcpy(resp + off, rr2, sizeof rr2);
    off += sizeof rr2;

    uint8_t out4[16]{};
    size_t len4 = 99;
    check(parse_response(resp, off, pkt, qlen, AF_INET, out4, sizeof out4, &len4) &&
          len4 == 4 && out4[0] == 93 && out4[1] == 184 && out4[2] == 216 && out4[3] == 34,
          "parse_response extracts A record and ignores AAAA");

    // AAAA query & parse on the same mixed answer style.
    uint8_t pkt6[512]{};
    size_t qlen6 = build_query(AF_INET6, "example.com", 0x5678u, pkt6, sizeof pkt6);
    check(qlen6 == 29 && pkt6[qlen6 - 3] == 28, "build_query AAAA sets QTYPE=28");
    uint8_t resp6[512]{};
    memcpy(resp6, pkt6, qlen6);
    resp6[2] = 0x81;
    resp6[3] = 0x80;
    resp6[7] = 1;
    memcpy(resp6 + qlen6, rr2, sizeof rr2);
    uint8_t out6[32]{};
    size_t len6 = 0;
    check(parse_response(resp6, qlen6 + sizeof rr2, pkt6, qlen6, AF_INET6, out6, sizeof out6, &len6) &&
          len6 == 16 && out6[0] == 0x26 && out6[15] == 0x46,
          "parse_response extracts AAAA record");

    // NXDOMAIN is authoritative empty; SERVFAIL is non-authoritative failure.
    resp6[3] = 0x83;  // NXDOMAIN
    check(parse_response(resp6, qlen6, pkt6, qlen6, AF_INET6, out6, sizeof out6, &len6) && len6 == 0,
          "parse_response treats NXDOMAIN as authoritative empty");
    resp6[3] = 0x82;  // SERVFAIL
    check(!parse_response(resp6, qlen6, pkt6, qlen6, AF_INET6, out6, sizeof out6, &len6),
          "parse_response treats SERVFAIL as retryable failure");

    // Corrupt answer RR name with 0x40 reserved label must stop cleanly.
    uint8_t bad_resp[512]{};
    memcpy(bad_resp, resp, off);
    bad_resp[qlen] = 0x41;
    size_t bad_len = 99;
    check(parse_response(bad_resp, off, pkt, qlen, AF_INET, out4, sizeof out4, &bad_len) && bad_len == 0,
          "parse_response aborts answer scan on reserved label type");
  }

  // 3. Bridge binary framing encode/decode.
  {
    uint8_t req[300]{};
    size_t rlen = encode_bridge_request(kBridgeAny, "idroid.run", req, sizeof req);
    check(rlen == 14 && req[0] == kBridgeVersion && req[1] == kBridgeAny && req[2] == 0 && req[3] == 10,
          "encode_bridge_request produces compact 4+N wire header");

    const uint8_t hdr[4] = {kBridgeVersion, kBridgeOk, 1, 1};
    uint8_t payload[20]{1, 2, 3, 4, 0x20, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t v4[16]{}, v6[32]{};
    size_t l4 = 0, l6 = 0;
    check(decode_bridge_response(hdr, payload, sizeof payload, v4, sizeof v4, &l4, v6, sizeof v6, &l6) &&
          l4 == 4 && v4[0] == 1 && v4[3] == 4 && l6 == 16 && v6[0] == 0x20 && v6[15] == 1,
          "decode_bridge_response unpacks v4 and v6");

    const uint8_t bad_hdr[4] = {kBridgeVersion, kBridgeOk, 17, 0};
    check(!decode_bridge_response(bad_hdr, payload, sizeof payload, v4, sizeof v4, &l4, v6, sizeof v6, &l6),
          "decode_bridge_response rejects count > 16");
  }

  // 4. DnsCache TTL, case/dot normalization, LRU bound, and O(1) epoch invalidation.
  {
    DnsCache cache;
    const uint8_t ip4[4] = {10, 0, 0, 42};
    const uint8_t ip6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    cache.store(AF_INET, "API.Example.com.", 1000, ip4, 4);
    cache.store(AF_INET6, "api.example.com", 1000, ip6, 16);

    uint8_t out[32]{};
    size_t len = 0;
    check(cache.lookup(AF_INET, "api.example.com", 5000, out, sizeof out, &len) &&
          len == 4 && memcmp(out, ip4, 4) == 0,
          "DnsCache hits positive IPv4 with normalized host");
    check(cache.lookup(AF_INET6, "api.example.com.", 5000, out, sizeof out, &len) &&
          len == 16 && memcmp(out, ip6, 16) == 0,
          "DnsCache stores IPv4 and IPv6 independently");
    check(!cache.lookup(AF_INET, "api.example.com", 1000 + kPositiveTtlMs, out, sizeof out, &len),
          "DnsCache expires positive entries at positive TTL");

    cache.store(AF_INET, "missing.invalid", 10000, nullptr, 0);
    len = 99;
    check(cache.lookup(AF_INET, "missing.invalid", 11000, out, sizeof out, &len) && len == 0,
          "DnsCache caches negative answers briefly");
    check(!cache.lookup(AF_INET, "missing.invalid", 10000 + kNegativeTtlMs, out, sizeof out, &len),
          "DnsCache expires negative entries at 2s");

    cache.store(AF_INET, "cached.example", 20000, ip4, 4);
    cache.bump_epoch();
    check(!cache.lookup(AF_INET, "cached.example", 20001, out, sizeof out, &len),
          "DnsCache bump_epoch invalidates prior network entries immediately");

    // Fill past kMaxCacheEntries to exercise bounded eviction.
    for (size_t i = 0; i < kMaxCacheEntries + 32; ++i) {
      char h[64];
      snprintf(h, sizeof h, "h%zu.example.com", i);
      cache.store(AF_INET, h, 30000 + i, ip4, 4);
    }
    check(!cache.lookup(AF_INET, "h0.example.com", 31000, out, sizeof out, &len),
          "DnsCache evicts oldest entries past capacity");
    check(cache.lookup(AF_INET, "h280.example.com", 31000, out, sizeof out, &len) && len == 4,
          "DnsCache retains recent entries after eviction");
  }

  if (failures) {
    fprintf(stderr, "dnstest: %d failed\n", failures);
    return 1;
  }
  printf("dnstest: all ok\n");
  return 0;
}
