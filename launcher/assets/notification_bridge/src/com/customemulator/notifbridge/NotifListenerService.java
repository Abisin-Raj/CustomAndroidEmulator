package com.customemulator.notifbridge;

import android.app.Notification;
import android.os.Bundle;
import android.service.notification.NotificationListenerService;
import android.service.notification.StatusBarNotification;
import java.io.BufferedWriter;
import java.io.OutputStreamWriter;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.CopyOnWriteArrayList;

public class NotifListenerService extends NotificationListenerService {
    private static final int PORT = 7779;
    private static final CopyOnWriteArrayList<BufferedWriter> CLIENTS = new CopyOnWriteArrayList<>();
    private static volatile boolean sServerStarted = false;

    private static synchronized void ensureServerStarted() {
        if (sServerStarted) {
            return;
        }
        sServerStarted = true;
        Thread serverThread = new Thread(new Runnable() {
            @Override
            public void run() {
                try (ServerSocket srv = new ServerSocket(PORT)) {
                    while (true) {
                        Socket sock = srv.accept();
                        sock.setTcpNoDelay(true);
                        BufferedWriter bw = new BufferedWriter(
                            new OutputStreamWriter(sock.getOutputStream(), StandardCharsets.UTF_8));
                        CLIENTS.add(bw);
                        try {
                            bw.write("{\"type\":\"ready\"}\n");
                            bw.flush();
                        } catch (Exception ignored) {
                            CLIENTS.remove(bw);
                        }
                    }
                } catch (Exception ignored) {
                    sServerStarted = false;
                }
            }
        }, "notif-bridge-apk-tcp");
        serverThread.setDaemon(true);
        serverThread.start();
    }

    private static String escapeJson(String s) {
        if (s == null) return "";
        StringBuilder sb = new StringBuilder(s.length() + 16);
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '\\': sb.append("\\\\"); break;
                case '"': sb.append("\\\""); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                default:
                    if (c >= 0x20) sb.append(c);
                    break;
            }
        }
        return sb.toString();
    }

    private static void broadcastJson(String jsonLine) {
        for (BufferedWriter w : CLIENTS) {
            try {
                w.write(jsonLine);
                w.write('\n');
                w.flush();
            } catch (Exception e) {
                CLIENTS.remove(w);
            }
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        ensureServerStarted();
    }

    @Override
    public void onListenerConnected() {
        super.onListenerConnected();
        ensureServerStarted();
        broadcastJson("{\"type\":\"ready\"}");
    }

    @Override
    public void onNotificationPosted(StatusBarNotification sbn) {
        if (sbn == null) return;
        ensureServerStarted();
        Notification notif = sbn.getNotification();
        String title = "";
        String text = "";
        if (notif != null && notif.extras != null) {
            Bundle extras = notif.extras;
            CharSequence t = extras.getCharSequence(Notification.EXTRA_TITLE);
            CharSequence b = extras.getCharSequence(Notification.EXTRA_TEXT);
            if (t != null) title = t.toString();
            if (b != null) text = b.toString();
        }
        String json = String.format(
            "{\"type\":\"posted\",\"pkg\":\"%s\",\"key\":\"%s\",\"ongoing\":%s,\"title\":\"%s\",\"text\":\"%s\",\"ts\":%d}",
            escapeJson(sbn.getPackageName()),
            escapeJson(sbn.getKey()),
            sbn.isOngoing() ? "true" : "false",
            escapeJson(title),
            escapeJson(text),
            System.currentTimeMillis());
        broadcastJson(json);
    }
}
