# WiiBrowser27

A modern **proxy-rendered web browser** for Nintendo Wii.

A lightweight **Playwright + headless Chromium** proxy server (`server/server.py`) renders real modern web pages at `640×436` (with full JS, CSS, and HTTPS support) and streams fast baseline JPEGs to the Wii client (`boot.dol`), which draws a crisp `640×480` browser toolbar + **Wii Remote IR pointer** + **USB keyboard** controls!

## Controls
- **Wii Remote Pointer + `A`:** Click toolbar buttons (`<`, `>`, `R`, `URL`, `H`) or click directly on web pages
- **D-Pad Up / Down:** Scroll the page
- **USB Keyboard:** Type straight into focused inputs (`Enter`, `Backspace`, `Tab`, arrow keys)
- **`+` (or `Ctrl+L`):** Open URL / Search input
- **`HOME` / `START`:** Exit to Homebrew Channel

## Running the Proxy Server (PC)
```bash
cd server
python -m venv .venv
.venv\Scripts\activate
pip install -r requirements.txt
playwright install chromium
python server.py
```
Default port is **`8090`** (separate from WiiTube's proxy on `8080`).

## Deploying to Railway
`server/Dockerfile` is ready to deploy directly to Railway — set your Wii's `sd:/apps/wiibrowser27/server.cfg` to your Railway URL (e.g. `https://your-app.up.railway.app`).

## Configuration
Edit `sd:/apps/wiibrowser27/server.cfg` (or `usb:/apps/wiibrowser27/server.cfg`) with a single line containing your proxy server URL:
```
http://192.168.1.11:8090
```
