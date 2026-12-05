package com.memguard.app;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.webkit.JsResult;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import android.widget.Toast;

public class MainActivity extends Activity {

    static final String BASE = "http://127.0.0.1:8786/";

    private FrameLayout root;
    private WebView web;
    private Bridge bridge;
    private boolean offline = false;
    private boolean autoStarted = false;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);

        root = new FrameLayout(this);
        root.setBackgroundColor(Color.parseColor("#0B0E14"));

        try {
            web = new WebView(this);
        } catch (Throwable t) {
            Toast.makeText(this, "系统缺少 WebView，无法打开界面", Toast.LENGTH_LONG).show();
            finish();
            return;
        }

        WebSettings s = web.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setSupportZoom(false);
        s.setTextZoom(100);
        s.setCacheMode(WebSettings.LOAD_NO_CACHE);
        s.setMediaPlaybackRequiresUserGesture(true);
        if (Build.VERSION.SDK_INT >= 26) {
            s.setSafeBrowsingEnabled(false);
        }

        web.setBackgroundColor(Color.parseColor("#0B0E14"));
        web.setOverScrollMode(View.OVER_SCROLL_NEVER);

        bridge = new Bridge(this);
        web.addJavascriptInterface(bridge, "MemGuardBridge");

        web.setWebChromeClient(new WebChromeClient() {
            @Override
            public boolean onJsAlert(WebView v, String url, String msg, final JsResult r) {
                new AlertDialog.Builder(MainActivity.this)
                        .setMessage(msg)
                        .setCancelable(false)
                        .setPositiveButton("知道了", new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int w) {
                                r.confirm();
                            }
                        })
                        .show();
                return true;
            }

            @Override
            public boolean onJsConfirm(WebView v, String url, String msg, final JsResult r) {
                new AlertDialog.Builder(MainActivity.this)
                        .setMessage(msg)
                        .setCancelable(false)
                        .setPositiveButton("确定", new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int w) {
                                r.confirm();
                            }
                        })
                        .setNegativeButton("取消", new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int w) {
                                r.cancel();
                            }
                        })
                        .show();
                return true;
            }
        });

        web.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest req) {
                Uri u = req.getUrl();
                if (u == null) return false;
                String host = u.getHost();
                if (host != null && (host.equals("127.0.0.1") || host.equals("localhost"))) {
                    return false;
                }
                try {
                    startActivity(new Intent(Intent.ACTION_VIEW, u));
                } catch (Throwable ignore) {
                }
                return true;
            }

            @Override
            public void onPageFinished(WebView v, String url) {
                if (url != null && url.startsWith("http")) offline = false;
            }

            @Override
            public void onReceivedError(WebView v, WebResourceRequest req, WebResourceError err) {
                if (req != null && req.isForMainFrame()) showOffline();
            }

            @SuppressWarnings("deprecation")
            @Override
            public void onReceivedError(WebView v, int code, String desc, String failingUrl) {
                showOffline();
            }
        });

        root.addView(web, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        setContentView(root);

        applyInsets();
        root.requestApplyInsets();
        web.loadUrl(BASE);
    }

    private void applyInsets() {
        if (Build.VERSION.SDK_INT < 30) return;
        getWindow().setStatusBarColor(Color.TRANSPARENT);
        getWindow().setNavigationBarColor(Color.parseColor("#0B0E14"));
        root.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars());
                android.graphics.Insets ime = insets.getInsets(WindowInsets.Type.ime());
                v.setPadding(bars.left, bars.top, bars.right, Math.max(bars.bottom, ime.bottom));
                return insets;
            }
        });
    }

    void showOffline() {
        if (offline) return;
        offline = true;
        web.loadDataWithBaseURL(null, Offline.HTML, "text/html", "utf-8", null);
        // 临时 root 常见情况：守护进程没起来。这里自动试一次，失败再让用户手动点
        if (!autoStarted) {
            autoStarted = true;
            web.postDelayed(new Runnable() {
                @Override
                public void run() {
                    startDaemonAsync();
                }
            }, 700);
        }
    }

    void reload() {
        offline = false;
        web.loadUrl(BASE);
    }

    /** 用 root 拉起守护进程（阻塞版，供开机广播复用） */
    static boolean startDaemonBlocking() {
        String[] candidates = {
                "/data/adb/modules/memguard/bin/memguard",
                "/data/adb/modules_update/memguard/bin/memguard",
                "memguard"
        };
        for (String bin : candidates) {
            try {
                Process p = Runtime.getRuntime().exec(
                        new String[]{"su", "-c", bin + " --start --port 8786"});
                if (p.waitFor() == 0) return true;
            } catch (Throwable ignore) {
            }
        }
        return false;
    }

    /** 用 root 手动拉起守护进程，给临时 root / 没装模块的情况兜底 */
    void startDaemonAsync() {
        Toast.makeText(this, "正在请求 root…", Toast.LENGTH_SHORT).show();
        new Thread(new Runnable() {
            @Override
            public void run() {
                final boolean ok = startDaemonBlocking();
                runOnUiThread(new Runnable() {
                    @Override
                    public void run() {
                        Toast.makeText(MainActivity.this,
                                ok ? "已启动" : "启动失败：没有可用的 root 或二进制",
                                Toast.LENGTH_LONG).show();
                        if (ok) {
                            web.postDelayed(new Runnable() {
                                @Override
                                public void run() {
                                    reload();
                                }
                            }, 1200);
                        }
                    }
                });
            }
        }).start();
    }

    @Override
    public void onBackPressed() {
        if (web != null && web.canGoBack()) {
            web.goBack();
        } else {
            super.onBackPressed();
        }
    }

    @Override
    protected void onDestroy() {
        if (web != null) {
            web.removeJavascriptInterface("MemGuardBridge");
            web.destroy();
            web = null;
        }
        super.onDestroy();
    }
}
