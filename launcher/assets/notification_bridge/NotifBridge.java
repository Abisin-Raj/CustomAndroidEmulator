import android.content.ComponentName;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Looper;
import java.io.BufferedWriter;
import java.io.OutputStreamWriter;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.CopyOnWriteArrayList;

public final class NotifBridge {
    private static final CopyOnWriteArrayList<BufferedWriter> CLIENTS = new CopyOnWriteArrayList<>();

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

    private static String extractNotificationField(Object sbn, String field) {
        try {
            Method getNotif = sbn.getClass().getMethod("getNotification");
            Object notif = getNotif.invoke(sbn);
            if (notif == null) return "";
            Bundle extras = (Bundle) notif.getClass().getField("extras").get(notif);
            if (extras == null) return "";
            CharSequence cs = extras.getCharSequence(field);
            return cs != null ? cs.toString() : "";
        } catch (Exception ignored) {
            return "";
        }
    }

    public static void main(String[] args) throws Exception {
        final int port = args.length > 0 ? Integer.parseInt(args[0]) : 7779;
        Looper.prepareMainLooper();

        Thread serverThread = new Thread(new Runnable() {
            @Override
            public void run() {
                try (ServerSocket srv = new ServerSocket(port)) {
                    while (true) {
                        Socket sock = srv.accept();
                        sock.setTcpNoDelay(true);
                        BufferedWriter bw = new BufferedWriter(
                            new OutputStreamWriter(sock.getOutputStream(), StandardCharsets.UTF_8));
                        CLIENTS.add(bw);
                    }
                } catch (Exception e) {
                    e.printStackTrace();
                }
            }
        }, "notif-tcp-server");
        serverThread.setDaemon(true);
        serverThread.start();

        Class<?> smClass = Class.forName("android.os.ServiceManager");
        IBinder binder = (IBinder) smClass.getMethod("getService", String.class).invoke(null, "notification");
        Class<?> inmStub = Class.forName("android.app.INotificationManager$Stub");
        Object inm = inmStub.getMethod("asInterface", IBinder.class).invoke(null, binder);

        Class<?> listenerIntf = Class.forName("android.service.notification.INotificationListener");
        Class<?> listenerStub = Class.forName("android.service.notification.INotificationListener$Stub");

        Object proxy = Proxy.newProxyInstance(
            NotifBridge.class.getClassLoader(),
            new Class<?>[]{listenerIntf},
            new InvocationHandler() {
                @Override
                public Object invoke(Object p, Method m, Object[] mArgs) throws Throwable {
                    String name = m.getName();
                    if ("asBinder".equals(name)) {
                        return null;
                    }
                    if ("onNotificationPosted".equals(name) && mArgs != null && mArgs.length >= 1 && mArgs[0] != null) {
                        Object holder = mArgs[0];
                        Object sbn = holder.getClass().getMethod("get").invoke(holder);
                        if (sbn != null) {
                            String pkg = String.valueOf(sbn.getClass().getMethod("getPackageName").invoke(sbn));
                            String key = String.valueOf(sbn.getClass().getMethod("getKey").invoke(sbn));
                            boolean ongoing = (Boolean) sbn.getClass().getMethod("isOngoing").invoke(sbn);
                            String title = extractNotificationField(sbn, "android.title");
                            String text = extractNotificationField(sbn, "android.text");
                            String json = String.format(
                                "{\"type\":\"posted\",\"pkg\":\"%s\",\"key\":\"%s\",\"ongoing\":%s,\"title\":\"%s\",\"text\":\"%s\",\"ts\":%d}",
                                escapeJson(pkg), escapeJson(key), ongoing ? "true" : "false",
                                escapeJson(title), escapeJson(text), System.currentTimeMillis());
                            broadcastJson(json);
                        }
                    }
                    return null;
                }
            });

        // Register listener via INotificationManager.registerListener if available
        try {
            Method reg = inm.getClass().getMethod(
                "registerListener", listenerIntf, ComponentName.class, int.class);
            reg.invoke(inm, proxy, new ComponentName("android", "NotifBridge"), -1);
            broadcastJson("{\"type\":\"ready\"}");
        } catch (Throwable t) {
            broadcastJson("{\"type\":\"error\",\"msg\":\"" + escapeJson(t.toString()) + "\"}");
        }

        Looper.loop();
    }
}
