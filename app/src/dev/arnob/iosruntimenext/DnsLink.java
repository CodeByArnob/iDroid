// SPDX-License-Identifier: GPL-3.0-or-later

package dev.arnob.iosruntimenext;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.net.Network;
import android.os.Process;
import android.os.SystemClock;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.UnknownHostException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;

/**
 * App-side DNS bridge listening at <home>/dns.sock.
 *
 * Resolving inside the Android app via ConnectivityManager.getActiveNetwork().getAllByName()
 * avoids /dev/socket/dnsproxyd SELinux denials on restricted devices and automatically obeys
 * Android Private DNS (DoT/DoH), active VPNs, and cellular/Wi-Fi split DNS.
 */
final class DnsLink {
    private static final int IO_TIMEOUT_MS = 5000;
    private static DnsLink current;

    private final Context app;
    private final File socketFile;
    private final LocalSocket listenerSocket;
    private final DnsBridgeProtocol.Cache cache = new DnsBridgeProtocol.Cache(DnsBridgeProtocol.DEFAULT_CACHE_CAP);
    private final ThreadPoolExecutor workers;
    private volatile boolean stopped;

    private DnsLink(Context app, File socketFile, LocalSocket listenerSocket, ThreadPoolExecutor workers) {
        this.app = app;
        this.socketFile = socketFile;
        this.listenerSocket = listenerSocket;
        this.workers = workers;
    }

    static File socketPath(File home) {
        return new File(home, "dns.sock");
    }

    static synchronized void start(Context context, File home) {
        if (context == null || home == null) return;
        File path = socketPath(home);
        if (current != null && current.socketFile.equals(path) && !current.stopped && path.exists()) return;
        if (current != null) current.close();

        Context app = context.getApplicationContext();
        path.delete();
        LocalSocket bound = new LocalSocket(LocalSocket.SOCKET_STREAM);
        LocalServerSocket server;
        try {
            bound.bind(new LocalSocketAddress(path.getPath(), LocalSocketAddress.Namespace.FILESYSTEM));
            server = new LocalServerSocket(bound.getFileDescriptor());
        } catch (IOException e) {
            try { bound.close(); } catch (IOException c) { e.addSuppressed(c); }
            Log.w("iDroid", "Cannot start DNS bridge listener", e);
            current = null;
            return;
        }

        ThreadPoolExecutor pool = new ThreadPoolExecutor(
                4, 16, 30L, TimeUnit.SECONDS,
                new LinkedBlockingQueue<>(64),
                r -> {
                    Thread t = new Thread(r, "idroid-dns-worker");
                    t.setDaemon(true);
                    return t;
                });
        DnsLink link = new DnsLink(app, path, bound, pool);
        current = link;

        Thread acceptThread = new Thread(() -> link.acceptLoop(server), "idroid-dns-accept");
        acceptThread.setDaemon(true);
        acceptThread.start();
    }

    static void clearCache() {
        DnsLink link;
        synchronized (DnsLink.class) {
            link = current;
        }
        if (link != null) link.cache.clear();
    }

    private void close() {
        stopped = true;
        cache.clear();
        try { listenerSocket.close(); } catch (IOException ignored) {}
        workers.shutdownNow();
    }

    private void acceptLoop(LocalServerSocket server) {
        try {
            while (!stopped) {
                LocalSocket client = server.accept();
                try {
                    workers.execute(() -> handleClient(client));
                } catch (RejectedExecutionException busy) {
                    try { client.close(); } catch (IOException ignored) {}
                }
            }
        } catch (IOException e) {
            if (!stopped) Log.w("iDroid", "DNS bridge listener stopped", e);
        } finally {
            stopped = true;
            try { listenerSocket.close(); } catch (IOException ignored) {}
        }
    }

    private void handleClient(LocalSocket client) {
        try (LocalSocket s = client) {
            if (s.getPeerCredentials().getUid() != Process.myUid()) return;
            s.setSoTimeout(IO_TIMEOUT_MS);
            InputStream in = s.getInputStream();
            OutputStream out = s.getOutputStream();
            ConnectivityManager cm = app.getSystemService(ConnectivityManager.class);
            DnsBridgeProtocol.Request req;
            while (!stopped && (req = DnsBridgeProtocol.decodeRequest(in)) != null) {
                byte[] reply;
                if (!req.valid) {
                    reply = DnsBridgeProtocol.encodeResponse(
                            DnsBridgeProtocol.STATUS_INVALID, req.family,
                            Collections.emptyList(), Collections.emptyList());
                } else {
                    DnsBridgeProtocol.Cache.Record entry = resolve(cm, req.host);
                    reply = DnsBridgeProtocol.encodeResponse(entry.status, req.family, entry.v4, entry.v6);
                }
                out.write(reply);
                out.flush();
            }
        } catch (IOException ignored) {
        }
    }

    private DnsBridgeProtocol.Cache.Record resolve(ConnectivityManager cm, String host) {
        long now = SystemClock.elapsedRealtime();
        DnsBridgeProtocol.Cache.Record cached = cache.get(host, now);
        if (cached != null) return cached;

        List<byte[]> v4 = new ArrayList<>();
        List<byte[]> v6 = new ArrayList<>();
        byte status = DnsBridgeProtocol.STATUS_NOT_FOUND;
        try {
            Network active = cm != null ? cm.getActiveNetwork() : null;
            InetAddress[] addrs = active != null ? active.getAllByName(host) : InetAddress.getAllByName(host);
            if (addrs != null) {
                for (InetAddress addr : addrs) {
                    if (addr instanceof Inet4Address) {
                        if (v4.size() < DnsBridgeProtocol.MAX_ADDRS) v4.add(addr.getAddress());
                    } else if (addr instanceof Inet6Address) {
                        if (v6.size() < DnsBridgeProtocol.MAX_ADDRS) v6.add(addr.getAddress());
                    }
                }
            }
            if (!v4.isEmpty() || !v6.isEmpty()) status = DnsBridgeProtocol.STATUS_OK;
        } catch (UnknownHostException | SecurityException ignored) {
        }

        long after = SystemClock.elapsedRealtime();
        cache.put(host, status, v4, v6, after);
        return new DnsBridgeProtocol.Cache.Record(status, v4, v6, after + DnsBridgeProtocol.POSITIVE_TTL_MS);
    }
}
