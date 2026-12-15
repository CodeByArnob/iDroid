// SPDX-License-Identifier: GPL-3.0-or-later

package dev.arnob.iosruntimenext;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.RouteInfo;
import android.os.Build;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/** The default network's IPv4 prefixes and next hop, which an app cannot read from Linux's
 * routing tables. Keep one subscription across panel reconnections and activity recreation. */
final class NetworkLink extends ConnectivityManager.NetworkCallback {
    private static NetworkLink current;
    private final ConnectivityManager cm;
    private final File file;
    private Network active;
    private byte[] lastRoutes;
    private byte[] lastDns;

    private NetworkLink(ConnectivityManager cm, File home) {
        this.cm = cm;
        this.file = new File(home, "network-v4");
    }

    static synchronized void start(Context context, File home) {
        DnsLink.start(context, home);
        ConnectivityManager cm = context.getApplicationContext().getSystemService(ConnectivityManager.class);
        if (cm == null || (current != null && current.file.getParentFile().equals(home))) return;
        try {
            if (current != null) cm.unregisterNetworkCallback(current);
            current = new NetworkLink(cm, home);
            current.active = cm.getActiveNetwork();
            current.write(current.active == null ? null : cm.getLinkProperties(current.active));
            cm.registerDefaultNetworkCallback(current);
        } catch (RuntimeException e) {
            current = null;
            Log.w("iDroid", "Default network unavailable", e);
        }
    }

    @Override public void onAvailable(Network network) {
        LinkProperties props = null;
        try {
            props = cm.getLinkProperties(network);
        } catch (RuntimeException ignored) {
        }
        synchronized (NetworkLink.class) {
            if (current != this) return;
            boolean switched = active == null || !active.equals(network);
            active = network;
            if (switched) DnsLink.clearCache();
            write(props);
        }
    }

    @Override public void onCapabilitiesChanged(Network network, NetworkCapabilities caps) {
        LinkProperties props = null;
        synchronized (NetworkLink.class) {
            if (current != this) return;
            if (active != null && active.equals(network)) return;
            active = network;
            DnsLink.clearCache();
        }
        try {
            props = cm.getLinkProperties(network);
        } catch (RuntimeException ignored) {
        }
        synchronized (NetworkLink.class) {
            if (current != this || !network.equals(active)) return;
            write(props);
        }
    }

    @Override public void onLinkPropertiesChanged(Network network, LinkProperties properties) {
        synchronized (NetworkLink.class) {
            if (current != this) return;
            active = network;
            DnsLink.clearCache();
            write(properties);
        }
    }

    @Override public void onLost(Network network) {
        synchronized (NetworkLink.class) {
            if (current != this || (active != null && !network.equals(active))) return;
            active = null;
            DnsLink.clearCache();
            write(null);
        }
    }

    // One 16-byte record per IPv4 address. A direct default has no gateway.
    private void write(LinkProperties properties) {
        ByteArrayOutputStream buf = new ByteArrayOutputStream(64);
        try (DataOutputStream out = new DataOutputStream(buf)) {
            if (properties != null) {
                byte[] gateway = new byte[4];
                boolean hasDefault = false;
                for (RouteInfo r : properties.getRoutes()) {
                    if (r.isDefaultRoute() && r.getDestination().getAddress() instanceof Inet4Address) {
                        hasDefault = true;
                        if (r.getGateway() instanceof Inet4Address) gateway = r.getGateway().getAddress();
                        break;
                    }
                }
                for (LinkAddress a : properties.getLinkAddresses()) {
                    if (!(a.getAddress() instanceof Inet4Address)) continue;
                    out.write(a.getAddress().getAddress());
                    int prefix = a.getPrefixLength();
                    out.writeInt(prefix == 0 ? 0 : -1 << (32 - prefix));
                    out.write(gateway);
                    out.writeInt(hasDefault ? 1 : 0);
                }
            }
        } catch (IOException ignored) {
        }
        byte[] payload = buf.toByteArray();
        if (lastRoutes == null || !Arrays.equals(lastRoutes, payload) || !file.exists()) {
            File tmp = new File(file.getParentFile(), "network-v4.tmp");
            try {
                try (FileOutputStream fos = new FileOutputStream(tmp)) {
                    fos.write(payload);
                }
                if (!tmp.renameTo(file)) throw new IOException("Cannot publish IPv4 routes");
                lastRoutes = payload;
            } catch (IOException e) {
                tmp.delete();
                file.delete();
                lastRoutes = null;
                writeDns(null);
                Log.w("iDroid", "Cannot update network-v4", e);
                return;
            }
        }
        writeDns(properties);
        WifiLink.refresh();
    }

    // The default network's DNS servers, one per line, for the kernel's UDP resolver
    // fallback on devices where Android's dnsproxyd socket is not connectable from an
    // app UID (and there is no /etc/resolv.conf to fall back on).
    //
    // Publish an empty list on a network with strict or active opportunistic
    // Private DNS so the guest cannot use a plaintext fallback there.
    private void writeDns(LinkProperties properties) {
        ByteArrayOutputStream buf = new ByteArrayOutputStream(64);
        if (properties != null && !privateDnsActive(properties)) {
            for (InetAddress a : properties.getDnsServers()) {
                String host = a.getHostAddress();
                if (host != null) {
                    byte[] line = (host + "\n").getBytes(StandardCharsets.UTF_8);
                    buf.write(line, 0, line.length);
                }
            }
        }
        byte[] payload = buf.toByteArray();
        File dns = new File(file.getParentFile(), "network-dns");
        if (lastDns != null && Arrays.equals(lastDns, payload) && dns.exists()) return;
        File tmp = new File(file.getParentFile(), "network-dns.tmp");
        try {
            try (FileOutputStream fos = new FileOutputStream(tmp)) {
                fos.write(payload);
            }
            if (!tmp.renameTo(dns)) throw new IOException("Cannot publish DNS servers");
            lastDns = payload;
            DnsLink.clearCache();
        } catch (IOException e) {
            tmp.delete();
            dns.delete();
            lastDns = null;
            Log.w("iDroid", "Cannot update network-dns", e);
        }
    }

    private static boolean privateDnsActive(LinkProperties properties) {
        return Build.VERSION.SDK_INT >= 28
                && (properties.getPrivateDnsServerName() != null || properties.isPrivateDnsActive());
    }
}
