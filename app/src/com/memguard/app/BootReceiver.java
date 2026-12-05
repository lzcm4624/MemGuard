package com.memguard.app;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

import java.net.HttpURLConnection;
import java.net.URL;

/**
 * 开机 / 软重启（zygote 重启）后把守护进程拉起来。
 *
 * 软重启不会重新执行模块的 service.sh —— 那是 init 在真启动的 late_start 阶段跑的，
 * 而软重启只重启 zygote/system_server。所以这一步由 App 补上。
 *
 * 守护进程自己也会盯着 system_server 的 pid，一旦变了就重新应用规则，
 * 所以这里只要保证进程活着就够了，不需要 App 去调用需要令牌的接口。
 */
public class BootReceiver extends BroadcastReceiver {

    @Override
    public void onReceive(Context ctx, Intent it) {
        if (it == null) return;
        String action = it.getAction();
        if (!Intent.ACTION_BOOT_COMPLETED.equals(action)
                && !"android.intent.action.QUICKBOOT_POWERON".equals(action)
                && !"com.htc.intent.action.QUICKBOOT_POWERON".equals(action)) {
            return;
        }

        final PendingResult pr = goAsync();
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    if (!healthy()) {
                        MainActivity.startDaemonBlocking();
                    }
                } catch (Throwable ignore) {
                } finally {
                    try {
                        pr.finish();
                    } catch (Throwable ignore) {
                    }
                }
            }
        }).start();
    }

    /** 守护进程已经在跑就什么都不用做 */
    private static boolean healthy() {
        HttpURLConnection c = null;
        try {
            URL u = new URL(MainActivity.BASE + "health");
            c = (HttpURLConnection) u.openConnection();
            c.setConnectTimeout(700);
            c.setReadTimeout(700);
            c.setRequestMethod("GET");
            return c.getResponseCode() == 200;
        } catch (Throwable t) {
            return false;
        } finally {
            if (c != null) c.disconnect();
        }
    }
}
