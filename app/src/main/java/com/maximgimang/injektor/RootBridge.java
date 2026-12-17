package com.maximgimang.injektor;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;

/**
 * Root TCP-to-stdout bridge for 127.0.0.1:27055 when app-level socket()
 * fails with EPERM (e.g., ROM network restriction or eBPF sock_create block).
 */
public class RootBridge {

    private static final Object OUT_LOCK = new Object();
    private static volatile OutputStream activeClientOut = null;

    private static void emit(String line) {
        synchronized (OUT_LOCK) {
            System.out.println(line);
            System.out.flush();
        }
    }

    private static void startStdinReader() {
        Thread t = new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    BufferedReader in = new BufferedReader(new InputStreamReader(System.in));
                    String line;
                    while ((line = in.readLine()) != null) {
                        OutputStream out = activeClientOut;
                        if (out != null) {
                            try {
                                synchronized (out) {
                                    out.write((line + "\n").getBytes());
                                    out.flush();
                                }
                            } catch (Exception ignored) {}
                        }
                    }
                } catch (Exception ignored) {}
            }
        });
        t.setDaemon(true);
        t.start();
    }

    public static void main(String[] args) {
        int port = 27055;
        if (args != null && args.length > 0) {
            try {
                port = Integer.parseInt(args[0]);
            } catch (Exception ignored) {}
        }

        startStdinReader();
        ServerSocket server = null;
        try {
            server = new ServerSocket();
            server.setReuseAddress(true);
            server.bind(new java.net.InetSocketAddress(InetAddress.getByName("127.0.0.1"), port), 16);
            emit("LOG:[Bridge] RootBridge listening 127.0.0.1:" + port);

            while (true) {
                final Socket client = server.accept();
                new Thread(new Runnable() {
                    @Override
                    public void run() {
                        handleClient(client);
                    }
                }).start();
            }
        } catch (Exception e) {
            emit("LOG:[Bridge ERR] RootBridge: " + e.getMessage());
        } finally {
            if (server != null) {
                try { server.close(); } catch (Exception ignored) {}
            }
        }
    }

    private static void handleClient(Socket client) {
        try {
            BufferedReader br = new BufferedReader(new InputStreamReader(client.getInputStream()));
            String reqLine = br.readLine();
            if (reqLine == null) {
                client.close();
                return;
            }

            if (reqLine.startsWith("ESP:") || reqLine.startsWith("HUD:")
                    || reqLine.startsWith("FOV:") || reqLine.startsWith("LOG:")
                    || reqLine.startsWith("LOOTS:")) {
                activeClientOut = client.getOutputStream();
                String line = reqLine;
                do {
                    if (line.startsWith("ESP:") || line.startsWith("HUD:")
                            || line.startsWith("FOV:") || line.startsWith("LOG:")
                            || line.startsWith("LOOTS:")) {
                        emit(line);
                    }
                } while ((line = br.readLine()) != null);
                client.close();
                return;
            }

            int contentLen = 0;
            String header;
            while ((header = br.readLine()) != null && !header.isEmpty()) {
                if (header.toLowerCase().startsWith("content-length:")) {
                    contentLen = Integer.parseInt(header.substring(15).trim());
                }
            }
            String body = "";
            if (contentLen > 0) {
                char[] buf = new char[contentLen];
                int read = br.read(buf, 0, contentLen);
                if (read > 0) body = new String(buf, 0, read);
            }

            if (reqLine.contains("/esp") && !body.isEmpty()) {
                emit("ESP:" + body);
            } else if (reqLine.contains("/hud") && !body.isEmpty()) {
                emit("HUD:" + body);
            } else if (reqLine.contains("/log") && !body.isEmpty()) {
                emit("LOG:" + body);
            }

            OutputStream os = client.getOutputStream();
            os.write("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK".getBytes());
            os.flush();
            client.close();
        } catch (Exception ignored) {}
    }
}
