package com.memguard.app;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.util.Base64;
import android.webkit.JavascriptInterface;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.util.List;

/**
 * 页面的 JS 桥：补上 WebUI 拿不到的东西——应用中文名和图标。
 * 页面上通过 window.MemGuardBridge 访问；没有桥（用浏览器打开）时页面自动退回显示包名。
 */
public class Bridge {

    private final MainActivity act;
    private String cachedPackages;
    private int maxIconBytes = 3 * 1024 * 1024;
    private int iconBudget = 0;

    Bridge(MainActivity a) {
        this.act = a;
    }

    @JavascriptInterface
    public String packages() {
        if (cachedPackages != null) return cachedPackages;
        JSONArray arr = new JSONArray();
        try {
            PackageManager pm = act.getPackageManager();
            List<ApplicationInfo> list = pm.getInstalledApplications(0);
            for (ApplicationInfo ai : list) {
                JSONObject o = new JSONObject();
                o.put("pkg", ai.packageName);
                CharSequence label = ai.loadLabel(pm);
                if (label != null) o.put("label", label.toString());
                if ((ai.flags & ApplicationInfo.FLAG_SYSTEM) != 0) o.put("system", true);
                String icon = encodeIcon(ai.loadIcon(pm));
                if (icon != null) o.put("icon", icon);
                arr.put(o);
            }
        } catch (Throwable ignore) {
        }
        cachedPackages = arr.toString();
        return cachedPackages;
    }

    private String encodeIcon(Drawable d) {
        if (d == null || iconBudget > maxIconBytes) return null;
        try {
            int size = 48;
            Bitmap bmp = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(bmp);
            d.setBounds(0, 0, size, size);
            d.draw(c);
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            bmp.compress(Bitmap.CompressFormat.PNG, 90, bos);
            bmp.recycle();
            byte[] bytes = bos.toByteArray();
            iconBudget += bytes.length;
            return Base64.encodeToString(bytes, Base64.NO_WRAP);
        } catch (Throwable t) {
            return null;
        }
    }

    @JavascriptInterface
    public void startDaemon() {
        act.startDaemonAsync();
    }

    @JavascriptInterface
    public void retry() {
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.reload();
            }
        });
    }

    @JavascriptInterface
    public String version() {
        return "1.1.1";
    }
}
