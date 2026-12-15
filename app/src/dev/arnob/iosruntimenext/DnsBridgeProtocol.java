// SPDX-License-Identifier: GPL-3.0-or-later

package dev.arnob.iosruntimenext;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Compact framing and bounded TTL cache for the local Android DNS bridge (`dns.sock`).
 * Kept independent of Android framework classes so host JVM tests can verify every edge case.
 */
final class DnsBridgeProtocol {
    static final byte VERSION = 1;
    static final byte FAMILY_ANY = 0;
    static final byte FAMILY_V4 = 4;
    static final byte FAMILY_V6 = 6;

    static final byte STATUS_OK = 0;
    static final byte STATUS_NOT_FOUND = 1;
    static final byte STATUS_INVALID = 2;

    static final int MAX_HOST_LEN = 254;
    static final int MAX_ADDRS = 16;

    static final long POSITIVE_TTL_MS = 30_000L;
    static final long NEGATIVE_TTL_MS = 2_000L;
    static final int DEFAULT_CACHE_CAP = 256;

    static final class Request {
        final byte family;
        final String host;
        final boolean valid;

        private Request(byte family, String host, boolean valid) {
            this.family = family;
            this.host = host;
            this.valid = valid;
        }

        static Request invalid() {
            return new Request(FAMILY_ANY, "", false);
        }

        static Request valid(byte family, String host) {
            return new Request(family, host, true);
        }
    }

    static final class Response {
        final byte status;
        final List<byte[]> v4;
        final List<byte[]> v6;

        Response(byte status, List<byte[]> v4, List<byte[]> v6) {
            this.status = status;
            this.v4 = v4;
            this.v6 = v6;
        }
    }

    private DnsBridgeProtocol() {}

    static boolean isValidHost(String host) {
        if (host == null) return false;
        int len = host.length();
        if (len == 0 || len > MAX_HOST_LEN) return false;
        for (int i = 0; i < len; i++) {
            char c = host.charAt(i);
            if (c <= ' ' || c > 0x7e || c == '"' || c == '\\') return false;
        }
        return true;
    }

    static String normalizeCacheKey(String host) {
        String lower = host.toLowerCase(Locale.ROOT);
        while (lower.length() > 1 && lower.endsWith(".")) {
            lower = lower.substring(0, lower.length() - 1);
        }
        return lower;
    }

    static byte[] encodeRequest(byte family, String host) {
        if (family != FAMILY_ANY && family != FAMILY_V4 && family != FAMILY_V6) {
            throw new IllegalArgumentException("unsupported family: " + family);
        }
        if (!isValidHost(host)) {
            throw new IllegalArgumentException("invalid host");
        }
        byte[] name = host.getBytes(StandardCharsets.UTF_8);
        if (name.length == 0 || name.length > MAX_HOST_LEN) {
            throw new IllegalArgumentException("invalid host bytes");
        }
        byte[] out = new byte[4 + name.length];
        out[0] = VERSION;
        out[1] = family;
        out[2] = (byte) ((name.length >>> 8) & 0xff);
        out[3] = (byte) (name.length & 0xff);
        System.arraycopy(name, 0, out, 4, name.length);
        return out;
    }

    /** Returns null cleanly on immediate EOF; returns Request.invalid() on malformed framing. */
    static Request decodeRequest(InputStream in) throws IOException {
        int b0 = in.read();
        if (b0 < 0) return null;
        byte[] rest = readExact(in, 3);
        byte version = (byte) b0;
        byte family = rest[0];
        int hostLen = ((rest[1] & 0xff) << 8) | (rest[2] & 0xff);
        if (version != VERSION ||
                (family != FAMILY_ANY && family != FAMILY_V4 && family != FAMILY_V6) ||
                hostLen <= 0 || hostLen > MAX_HOST_LEN) {
            return Request.invalid();
        }
        byte[] raw = readExact(in, hostLen);
        String host = new String(raw, StandardCharsets.UTF_8);
        if (!isValidHost(host)) return Request.invalid();
        return Request.valid(family, host);
    }

    static byte[] encodeResponse(byte status, byte family, List<byte[]> v4, List<byte[]> v6) {
        List<byte[]> outV4 = new ArrayList<>();
        if (family == FAMILY_ANY || family == FAMILY_V4) {
            if (v4 != null) {
                for (byte[] addr : v4) {
                    if (addr != null && addr.length == 4) {
                        outV4.add(addr);
                        if (outV4.size() == MAX_ADDRS) break;
                    }
                }
            }
        }
        List<byte[]> outV6 = new ArrayList<>();
        if (family == FAMILY_ANY || family == FAMILY_V6) {
            if (v6 != null) {
                for (byte[] addr : v6) {
                    if (addr != null && addr.length == 16) {
                        outV6.add(addr);
                        if (outV6.size() == MAX_ADDRS) break;
                    }
                }
            }
        }
        int total = 4 + outV4.size() * 4 + outV6.size() * 16;
        byte[] buf = new byte[total];
        buf[0] = VERSION;
        buf[1] = status;
        buf[2] = (byte) outV4.size();
        buf[3] = (byte) outV6.size();
        int off = 4;
        for (byte[] a : outV4) {
            System.arraycopy(a, 0, buf, off, 4);
            off += 4;
        }
        for (byte[] a : outV6) {
            System.arraycopy(a, 0, buf, off, 16);
            off += 16;
        }
        return buf;
    }

    static Response decodeResponse(byte[] buf) {
        if (buf == null || buf.length < 4 || buf[0] != VERSION) {
            throw new IllegalArgumentException("invalid response header");
        }
        byte status = buf[1];
        int n4 = buf[2] & 0xff;
        int n6 = buf[3] & 0xff;
        if (n4 > MAX_ADDRS || n6 > MAX_ADDRS || buf.length != 4 + n4 * 4 + n6 * 16) {
            throw new IllegalArgumentException("invalid response payload length");
        }
        int off = 4;
        List<byte[]> v4 = new ArrayList<>(n4);
        for (int i = 0; i < n4; i++) {
            byte[] a = new byte[4];
            System.arraycopy(buf, off, a, 0, 4);
            v4.add(a);
            off += 4;
        }
        List<byte[]> v6 = new ArrayList<>(n6);
        for (int i = 0; i < n6; i++) {
            byte[] a = new byte[16];
            System.arraycopy(buf, off, a, 0, 16);
            v6.add(a);
            off += 16;
        }
        return new Response(status, v4, v6);
    }

    private static byte[] readExact(InputStream in, int len) throws IOException {
        byte[] out = new byte[len];
        int off = 0;
        while (off < len) {
            int n = in.read(out, off, len - off);
            if (n < 0) throw new EOFException("truncated DNS bridge request");
            off += n;
        }
        return out;
    }

    /** Bounded access-order LRU + TTL cache, explicitly invalidated on network transitions. */
    static final class Cache {
        static final class Record {
            final byte status;
            final List<byte[]> v4;
            final List<byte[]> v6;
            final long expiresAtMs;

            Record(byte status, List<byte[]> v4, List<byte[]> v6, long expiresAtMs) {
                this.status = status;
                this.v4 = v4;
                this.v6 = v6;
                this.expiresAtMs = expiresAtMs;
            }
        }

        private final int maxEntries;
        private final LinkedHashMap<String, Record> map;

        Cache(int maxEntries) {
            if (maxEntries <= 0) throw new IllegalArgumentException("maxEntries <= 0");
            this.maxEntries = maxEntries;
            this.map = new LinkedHashMap<String, Record>(64, 0.75f, true) {
                @Override
                protected boolean removeEldestEntry(Map.Entry<String, Record> eldest) {
                    return size() > Cache.this.maxEntries;
                }
            };
        }

        synchronized Record get(String host, long nowMs) {
            String key = normalizeCacheKey(host);
            Record e = map.get(key);
            if (e == null) return null;
            if (nowMs >= e.expiresAtMs) {
                map.remove(key);
                return null;
            }
            return e;
        }

        synchronized void put(String host, byte status, List<byte[]> v4, List<byte[]> v6, long nowMs) {
            String key = normalizeCacheKey(host);
            long ttl = (status == STATUS_OK && (!v4.isEmpty() || !v6.isEmpty()))
                    ? POSITIVE_TTL_MS : NEGATIVE_TTL_MS;
            map.put(key, new Record(status, v4, v6, nowMs + ttl));
        }

        synchronized void clear() {
            map.clear();
        }

        synchronized int size() {
            return map.size();
        }
    }
}
