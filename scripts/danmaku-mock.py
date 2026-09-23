#!/usr/bin/env python3
"""danmaku-mock.py — R26 验证用的本地弹幕源（替代 api.dandanplay.net）

为什么需要它：R26 的验收要"百条弹幕滚动不掉帧"和"设置即时生效"，而真实弹幕源
需要 AppId/Secret + 外网。这个 mock 只实现 DanmakuClient 用到的两个接口
（`/api/v2/match` 与 `/api/v2/comment/{id}`），响应结构与真实接口同构。

用法：
    python danmaku-mock.py [端口] [条数]        # 默认 18083 / 120
    # 然后把 settings.json 的 dmBaseUrl 指到 http://127.0.0.1:18083
    # （应用内：Ctrl+, → 弹弹play 段可改；或直接改 settings.json）

造出来的数据刻意包含四类样本，用来覆盖 R26 的分支：
  * 滚动弹幕（模式 1）—— 占多数
  * 顶部固定（模式 5）/ 底部固定（模式 4）—— 验证三轨道池分流
  * 含屏蔽词的弹幕 —— 验证屏蔽词过滤（"广告" / "高能"）
  * 一条模式 7 高级弹幕 —— 应当被 C++ 侧 classify 丢弃、完全不渲染
"""
import json
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18083
COUNT = int(sys.argv[2]) if len(sys.argv) > 2 else 120

# 模式取值遵循 bilibili/弹弹play 约定：1-3 滚动 / 4 底部 / 5 顶部 / 6 逆向 / 7-8 高级
MODES = [1, 1, 1, 1, 1, 1, 4, 5]          # 滚动为主，穿插底部/顶部固定
COLORS = [0xFFFFFF, 0xFFD700, 0x7EE787, 0x7EC3F0, 0xFF7B72]


def build_comments():
    out = []
    # 0.2s 起、每 0.12s 一条：120 条约 14 秒发完，密度足以压到同屏上限
    for i in range(COUNT):
        t = round(0.2 + i * 0.12, 2)
        mode = MODES[i % len(MODES)]
        color = COLORS[i % len(COLORS)]
        out.append({"cid": i, "p": f"{t},{mode},{color},0",
                    "m": f"弹幕#{i} m{mode}"})
    # 屏蔽词样本：前两条应被屏蔽词拦掉，第三条必须留下（防止"过滤过宽"）
    out.append({"cid": 9001, "p": "1.00,1,16711680,0", "m": "这是广告请屏蔽"})
    out.append({"cid": 9002, "p": "1.20,1,16711680,0", "m": "前方高能预警"})
    out.append({"cid": 9003, "p": "1.40,1,65280,0", "m": "正常弹幕不该被屏蔽"})
    # 高级弹幕：classify(7) == Unsupported，应在 C++ 侧丢弃
    out.append({"cid": 9004, "p": "1.60,7,16777215,0", "m": "高级弹幕不应渲染"})
    return out


COMMENTS = build_comments()


class Handler(BaseHTTPRequestHandler):
    def _json(self, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _handle(self):
        if "/match" in self.path:
            self._json({"success": True, "errorCode": 0, "errorMessage": "",
                        "matches": [{"episodeId": 1,
                                     "animeTitle": "R26 验证番剧",
                                     "episodeTitle": "第 1 话"}]})
        elif "/comment/" in self.path:
            self._json({"success": True, "errorCode": 0, "errorMessage": "",
                        "count": len(COMMENTS), "comments": COMMENTS})
        else:
            self._json({"success": False, "errorCode": 404, "errorMessage": "unknown path"})

    def do_GET(self):
        self._handle()

    def do_POST(self):
        self._handle()

    def log_message(self, *args):  # 静音，避免刷屏
        pass


if __name__ == "__main__":
    n_scroll = sum(1 for c in COMMENTS if c["p"].split(",")[1] in ("1", "2", "3", "6"))
    n_fixed = len(COMMENTS) - n_scroll
    print(f"[mock] 127.0.0.1:{PORT} 就绪 | 弹幕 {len(COMMENTS)} 条"
          f"（滚动 {n_scroll} / 固定与高级 {n_fixed}）", flush=True)
    HTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
