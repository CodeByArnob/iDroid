// SPDX-License-Identifier: GPL-3.0-or-later
package dev.arnob.iosruntimenext;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

public final class DnsBridgeProtocolTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) throws IOException {
        byte[] req = DnsBridgeProtocol.encodeRequest(DnsBridgeProtocol.FAMILY_ANY, "Example.COM.");
        DnsBridgeProtocol.Request decoded = DnsBridgeProtocol.decodeRequest(new ByteArrayInputStream(req));
        check(decoded != null && decoded.valid, "valid request decoded");
        check(decoded.family == DnsBridgeProtocol.FAMILY_ANY, "family preserved");
        check("Example.COM.".equals(decoded.host), "host preserved");

        check(DnsBridgeProtocol.decodeRequest(new ByteArrayInputStream(new byte[0])) == null,
                "EOF returns null cleanly");

        byte[] badVer = new byte[]{2, 0, 0, 3, 'a', '.', 'b'};
        DnsBridgeProtocol.Request bad = DnsBridgeProtocol.decodeRequest(new ByteArrayInputStream(badVer));
        check(bad != null && !bad.valid, "unknown version marked invalid");

        byte[] badHost = new byte[]{1, 4, 0, 3, 'a', ' ', 'b'};
        DnsBridgeProtocol.Request ws = DnsBridgeProtocol.decodeRequest(new ByteArrayInputStream(badHost));
        check(ws != null && !ws.valid, "whitespace in host rejected");

        byte[] v4 = new byte[]{93, (byte) 184, (byte) 216, 34};
        byte[] v6 = new byte[16];
        v6[0] = 0x20;
        v6[15] = 1;
        List<byte[]> l4 = Collections.singletonList(v4);
        List<byte[]> l6 = Collections.singletonList(v6);

        byte[] respAll = DnsBridgeProtocol.encodeResponse(
                DnsBridgeProtocol.STATUS_OK, DnsBridgeProtocol.FAMILY_ANY, l4, l6);
        DnsBridgeProtocol.Response pAll = DnsBridgeProtocol.decodeResponse(respAll);
        check(pAll.status == DnsBridgeProtocol.STATUS_OK && pAll.v4.size() == 1 && pAll.v6.size() == 1,
                "FAMILY_ANY includes both v4 and v6");
        check(Arrays.equals(pAll.v4.get(0), v4) && Arrays.equals(pAll.v6.get(0), v6),
                "addresses round-tripped");

        byte[] resp4 = DnsBridgeProtocol.encodeResponse(
                DnsBridgeProtocol.STATUS_OK, DnsBridgeProtocol.FAMILY_V4, l4, l6);
        DnsBridgeProtocol.Response p4 = DnsBridgeProtocol.decodeResponse(resp4);
        check(p4.v4.size() == 1 && p4.v6.isEmpty(), "FAMILY_V4 filters out v6");

        DnsBridgeProtocol.Cache cache = new DnsBridgeProtocol.Cache(DnsBridgeProtocol.DEFAULT_CACHE_CAP);
        cache.put("API.Test.com.", DnsBridgeProtocol.STATUS_OK, l4, l6, 1000L);
        DnsBridgeProtocol.Cache.Record hit = cache.get("api.test.com", 10_000L);
        check(hit != null && hit.v4.size() == 1 && hit.v6.size() == 1, "cache normalizes and hits");
        check(cache.get("api.test.com", 1000L + DnsBridgeProtocol.POSITIVE_TTL_MS) == null,
                "cache expires at positive TTL");

        cache.put("missing.test", DnsBridgeProtocol.STATUS_NOT_FOUND,
                Collections.emptyList(), Collections.emptyList(), 20_000L);
        check(cache.get("missing.test", 21_000L) != null, "negative cache hits before 2s");
        check(cache.get("missing.test", 20_000L + DnsBridgeProtocol.NEGATIVE_TTL_MS) == null,
                "negative cache expires at 2s");

        cache.put("switch.test", DnsBridgeProtocol.STATUS_OK, l4, Collections.emptyList(), 30_000L);
        cache.clear();
        check(cache.size() == 0 && cache.get("switch.test", 30_001L) == null, "cache clear resets state");

        System.out.println("DnsBridgeProtocolTest: all ok");
    }
}
