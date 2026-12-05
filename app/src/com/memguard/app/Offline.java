package com.memguard.app;

/** 守护进程没起来时显示的本地页面（不联网，纯静态） */
final class Offline {

    private Offline() {}

    static final String HTML = "<!doctype html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
            + "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            + "<style>"
            + "*{box-sizing:border-box}"
            + "body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;"
            + "background:#0b0e14;color:#e8edf6;font-family:-apple-system,'Noto Sans CJK SC',sans-serif;"
            + "padding:26px}"
            + ".c{max-width:420px;width:100%;text-align:center}"
            + ".dot{width:52px;height:52px;border-radius:16px;margin:0 auto 20px;"
            + "background:linear-gradient(160deg,#3b4a66,#1d2430);position:relative}"
            + ".dot:after{content:'';position:absolute;inset:18px;border-radius:8px;"
            + "border:2px solid #5f6b7f}"
            + "h1{font-size:19px;font-weight:650;margin:0 0 10px}"
            + "p{font-size:13.5px;color:#8b98ad;line-height:1.75;margin:0 0 16px}"
            + "ul{text-align:left;font-size:12.5px;color:#5f6b7f;line-height:2;margin:0 0 24px;"
            + "padding-left:20px}"
            + "button{width:100%;border:0;border-radius:13px;padding:14px;font-size:14.5px;"
            + "font-weight:600;margin-bottom:10px;cursor:pointer;color:#e8edf6;background:#1b2230}"
            + "button.p{background:linear-gradient(180deg,#4f8cff,#2f6cf0);color:#fff}"
            + "button:active{transform:scale(.98);opacity:.9}"
            + "code{background:#151a23;padding:2px 6px;border-radius:5px;font-size:11.5px;"
            + "color:#8b98ad;word-break:break-all}"
            + "</style></head><body><div class=\"c\">"
            + "<div class=\"dot\"></div>"
            + "<h1>连不上守护进程</h1>"
            + "<p>MemGuard 的后台服务没有运行，所以界面打不开。<br>它需要 root 才能读取全部进程信息。</p>"
            + "<ul>"
            + "<li>模块装了但还没重启手机</li>"
            + "<li>root 是临时的，重启后掉线了</li>"
            + "<li>只装了 App，还没刷模块</li>"
            + "</ul>"
            + "<button class=\"p\" onclick=\"MemGuardBridge.retry()\">重试连接</button>"
            + "<button onclick=\"MemGuardBridge.startDaemon()\">用 root 启动守护进程</button>"
            + "<p style=\"margin-top:18px;font-size:11.5px;color:#4a5568\">"
            + "手动启动：<code>su -c '/data/adb/modules/memguard/bin/memguard --start'</code></p>"
            + "</div></body></html>";
}
