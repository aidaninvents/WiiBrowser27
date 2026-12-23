"""
WiiBrowser27 Proxy Server (Playwright + Headless Chromium + Flask)
Renders modern web pages to lightweight baseline JPEGs for Nintendo Wii.

Default port: 8090 (kept separate from WiiTube proxy on 8080).
Viewport: 640x436 (leaves 44px at the top of 640x480 for the Wii toolbar).
"""

import io
import os
import threading
import time
import urllib.parse
from concurrent.futures import Future

from flask import Flask, Response, jsonify, request
from PIL import Image
from playwright.sync_api import sync_playwright

VIEW_W = int(os.environ.get("VIEW_W", "640"))
VIEW_H = int(os.environ.get("VIEW_H", "436"))
PORT = int(os.environ.get("PORT", "8090"))
HOME_URL = os.environ.get("HOME_URL", f"http://127.0.0.1:{PORT}/home")
DEFAULT_JPEG_Q = int(os.environ.get("JPEG_Q", "70"))

app = Flask(__name__)


class BrowserWorker:
    """Runs Playwright sync API safely on a single dedicated thread."""

    def __init__(self):
        self._lock = threading.Lock()
        self._queue = []
        self._cond = threading.Condition(self._lock)
        self._ready = threading.Event()
        self.error = None
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()
        self._ready.wait(timeout=30)

    def _run(self):
        try:
            with sync_playwright() as p:
                browser = p.chromium.launch(
                    headless=True,
                    args=[
                        "--no-sandbox",
                        "--disable-dev-shm-usage",
                        "--disable-gpu",
                    ],
                )
                context = browser.new_context(
                    viewport={"width": VIEW_W, "height": VIEW_H},
                    device_scale_factor=1,
                    user_agent=(
                        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                        "AppleWebKit/537.36 (KHTML, like Gecko) "
                        "Chrome/131.0.0.0 Safari/537.36"
                    ),
                )
                page = context.new_page()
                page.set_default_timeout(15000)
                try:
                    page.goto(HOME_URL, wait_until="domcontentloaded", timeout=15000)
                except Exception as exc:
                    print(f"[WiiBrowser27] initial nav warning: {exc}")

                self._ready.set()

                while True:
                    with self._cond:
                        while not self._queue:
                            self._cond.wait()
                        fn, fut = self._queue.pop(0)
                    try:
                        res = fn(page)
                        fut.set_result(res)
                    except Exception as exc:
                        fut.set_exception(exc)
        except Exception as exc:
            self.error = str(exc)
            self._ready.set()
            print(f"[WiiBrowser27] FATAL worker error: {exc}")

    def call(self, fn, timeout=25):
        if self.error:
            raise RuntimeError(self.error)
        fut = Future()
        with self._cond:
            self._queue.append((fn, fut))
            self._cond.notify()
        return fut.result(timeout=timeout)


worker = BrowserWorker()


def normalize_url(raw: str) -> str:
    s = (raw or "").strip()
    if not s:
        return HOME_URL
    if s.startswith(("http://", "https://")):
        return s
    if " " in s or "." not in s:
        q = urllib.parse.quote_plus(s)
        return f"https://www.google.com/search?q={q}"
    return f"https://{s}"


def capture_jpeg(page, quality: int = DEFAULT_JPEG_Q) -> bytes:
    q = max(25, min(95, int(quality)))
    png_bytes = page.screenshot(type="png", full_page=False)
    img = Image.open(io.BytesIO(png_bytes)).convert("RGB")
    if img.size != (VIEW_W, VIEW_H):
        img = img.resize((VIEW_W, VIEW_H), Image.BILINEAR)
    out = io.BytesIO()
    img.save(out, format="JPEG", quality=q, optimize=False, progressive=False)
    return out.getvalue()


def jpeg_response(data: bytes, page_url: str = "") -> Response:
    resp = Response(data, mimetype="image/jpeg")
    resp.headers["Cache-Control"] = "no-store"
    resp.headers["X-WiiBrowser-URL"] = page_url[:240]
    resp.headers["Content-Length"] = str(len(data))
    return resp


@app.route("/home")
def home_page():
    html = """<!doctype html>
<html>
<head>
  <meta charset="utf-8">
  <title>WiiBrowser27 Start</title>
  <style>
    body { margin:0; font-family:system-ui,-apple-system,sans-serif; background:#0f172a; color:#f8fafc; display:flex; flex-direction:column; align-items:center; justify-content:center; height:436px; }
    h1 { margin:0 0 6px 0; font-size:34px; color:#38bdf8; }
    p { margin:0 0 22px 0; font-size:14px; color:#94a3b8; }
    form { display:flex; gap:8px; width:520px; margin-bottom:26px; }
    input { flex:1; padding:12px 14px; border-radius:10px; border:2px solid #38bdf8; background:#1e293b; color:#fff; font-size:15px; outline:none; }
    button { padding:12px 20px; border-radius:10px; border:2px solid #7dd3fc; background:#0284c7; color:#fff; font-weight:700; font-size:15px; cursor:pointer; }
    .links { display:flex; flex-wrap:wrap; justify-content:center; gap:10px; width:560px; }
    a { text-decoration:none; padding:10px 14px; border-radius:10px; background:#1e293b; border:2px solid #64748b; color:#e2e8f0; font-size:13px; font-weight:600; }
  </style>
</head>
<body>
  <h1>WiiBrowser27</h1>
  <p>Modern Web on Nintendo Wii</p>
  <form action="/search" method="get">
    <input name="q" placeholder="Search the web or enter a URL..." autofocus>
    <button type="submit">Go</button>
  </form>
  <div class="links">
    <a href="https://en.wikipedia.org/wiki/Main_Page">Wikipedia</a>
    <a href="https://wiibrew.org/wiki/Main_Page">WiiBrew</a>
    <a href="https://news.ycombinator.com">Hacker News</a>
    <a href="https://example.com">Example.com</a>
    <a href="https://www.google.com">Google</a>
  </div>
</body>
</html>"""
    return Response(html, mimetype="text/html")


@app.route("/search")
def search_redirect():
    q = (request.args.get("q") or "").strip()
    target = normalize_url(q)
    return Response(status=302, headers={"Location": target})


@app.route("/health")
def health():
    if worker.error:
        return jsonify({"ok": False, "error": worker.error}), 500
    info = worker.call(lambda p: {"url": p.url, "title": p.title()})
    return jsonify({"ok": True, "viewport": [VIEW_W, VIEW_H], **info})


@app.route("/status")
def status():
    info = worker.call(lambda p: (p.url or "", (p.title() or "").replace("\n", " ")))
    text = f"url={info[0]}\ntitle={info[1]}\n"
    return Response(text, mimetype="text/plain")


@app.route("/frame")
def frame():
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)
    def _do(p):
        if not p.url or p.url.startswith(("about:blank", "chrome-error:")):
            try:
                p.goto(HOME_URL, wait_until="domcontentloaded", timeout=15000)
                time.sleep(0.15)
            except Exception:
                pass
        return capture_jpeg(p, q), p.url
    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/nav")
def nav():
    raw_url = request.args.get("url", HOME_URL)
    target = normalize_url(raw_url)
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        try:
            p.goto(target, wait_until="domcontentloaded", timeout=15000)
        except Exception as exc:
            print(f"[WiiBrowser27] nav warning ({target}): {exc}")
        time.sleep(0.25)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/click")
def click():
    x = max(0, min(VIEW_W - 1, request.args.get("x", 0, type=int)))
    y = max(0, min(VIEW_H - 1, request.args.get("y", 0, type=int)))
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        p.mouse.click(x, y)
        try:
            p.wait_for_load_state("domcontentloaded", timeout=2500)
        except Exception:
            pass
        time.sleep(0.55)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/scroll")
def scroll():
    dy = max(-1000, min(1000, request.args.get("dy", 180, type=int)))
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        p.mouse.wheel(0, dy)
        time.sleep(0.15)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/type")
def type_text():
    text = request.args.get("text", "")
    enter = request.args.get("enter", "0") == "1"
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        if text:
            p.keyboard.type(text, delay=10)
        if enter:
            p.keyboard.press("Enter")
            try:
                p.wait_for_load_state("domcontentloaded", timeout=4000)
            except Exception:
                pass
        time.sleep(0.2)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/key")
def press_key():
    name = request.args.get("name", "")
    allowed = {
        "Backspace", "Enter", "Tab", "Escape",
        "ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight",
        "Delete", "Space", "Home", "End", "PageUp", "PageDown",
    }
    if name not in allowed:
        return jsonify({"ok": False, "error": f"disallowed key: {name}"}), 400
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        p.keyboard.press(name)
        time.sleep(0.15)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/back")
def back():
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        try:
            p.go_back(wait_until="domcontentloaded", timeout=8000)
        except Exception:
            pass
        time.sleep(0.15)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/forward")
def forward():
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        try:
            p.go_forward(wait_until="domcontentloaded", timeout=8000)
        except Exception:
            pass
        time.sleep(0.15)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


@app.route("/reload")
def reload_page():
    q = request.args.get("q", DEFAULT_JPEG_Q, type=int)

    def _do(p):
        try:
            p.reload(wait_until="domcontentloaded", timeout=12000)
        except Exception:
            pass
        time.sleep(0.15)
        return capture_jpeg(p, q), p.url

    data, url = worker.call(_do)
    return jpeg_response(data, url)


if __name__ == "__main__":
    print(f"[WiiBrowser27] Listening on 0.0.0.0:{PORT} ({VIEW_W}x{VIEW_H})")
    app.run(host="0.0.0.0", port=PORT, threaded=True)
