/*
 * WiiBrowser27 v0.2.1 (Wii Internet Channel Theme)
 * Proxy-rendered modern web browser for Nintendo Wii.
 *
 * - Classic glossy Wii silver/white toolbar with signature Wii aqua highlights
 * - Fixes Wii Remote IR clicking via WPAD_SetVRes(WPAD_CHAN_0, 640, 480)
 * - Retry helper open_tcp_socket() for IOS socket error -6 (-ENXIO)
 * - Real anti-aliased TrueType font (RodinPro via stb_truetype.h)
 * - Built-in /home start page on server/server.py
 */

#include <gccore.h>
#include <ogcsys.h>
#include <wiiuse/wpad.h>
#include <wiikeyboard/keyboard.h>
#include <network.h>
#include <fat.h>

#include <ctype.h>
#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "stb_image.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include "wii_cursor.h"

extern const u8 font_ttf[];
extern const u8 font_ttf_end[];

#define SCREEN_W    640
#define SCREEN_H    480
#define BAR_H       44
#define VIEW_H      (SCREEN_H - BAR_H)
#define MAX_JPEG    (768 * 1024)
#define MAX_URL     256

#ifndef INADDR_NONE
#define INADDR_NONE ((u32)0xFFFFFFFFU)
#endif

static GXRModeObj *rmode = NULL;
static uint32_t *xfb[2] = { NULL, NULL };
static int fb_idx = 0;

static uint8_t canvas[SCREEN_W * SCREEN_H * 3];
static uint8_t page_rgb[SCREEN_W * VIEW_H * 3];
static bool has_page = false;

static stbtt_fontinfo ttf;
static bool font_ok = false;

static char server_host[128] = "192.168.1.11";
static int  server_port = 8090;
static char current_url[MAX_URL] = "http://192.168.1.11:8090/home";
static char input_buf[MAX_URL] = "";
static char status_msg[96] = "Connecting...";
static bool url_mode = false;
static bool dirty_frame = true;

static int ptr_x = SCREEN_W / 2;
static int ptr_y = SCREEN_H / 2;
static bool flip_v = false;
static bool flip_h = false;

static void fill_rect(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCREEN_W) w = SCREEN_W - x;
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    if (w <= 0 || h <= 0) return;

    for (int py = y; py < y + h; py++) {
        uint8_t *p = canvas + (py * SCREEN_W + x) * 3;
        for (int px = 0; px < w; px++) {
            p[0] = r; p[1] = g; p[2] = b;
            p += 3;
        }
    }
}

static void fill_vgrad(int x, int y, int w, int h,
                       uint8_t r1, uint8_t g1, uint8_t b1,
                       uint8_t r2, uint8_t g2, uint8_t b2) {
    if (h <= 1) { fill_rect(x, y, w, h, r1, g1, b1); return; }
    for (int i = 0; i < h; i++) {
        uint8_t r = (uint8_t)(r1 + ((int)(r2 - r1) * i) / (h - 1));
        uint8_t g = (uint8_t)(g1 + ((int)(g2 - g1) * i) / (h - 1));
        uint8_t b = (uint8_t)(b1 + ((int)(b2 - b1) * i) / (h - 1));
        fill_rect(x, y + i, w, 1, r, g, b);
    }
}

static void stroke_rect(int x, int y, int w, int h, int t, uint8_t r, uint8_t g, uint8_t b) {
    fill_rect(x, y, w, t, r, g, b);
    fill_rect(x, y + h - t, w, t, r, g, b);
    fill_rect(x, y, t, h, r, g, b);
    fill_rect(x + w - t, y, t, h, r, g, b);
}

static void draw_ttf(int x, int y, float px_h, const char *s, int max_w, uint8_t r, uint8_t g, uint8_t b) {
    if (!font_ok || !s || !*s) return;
    float scale = stbtt_ScaleForPixelHeight(&ttf, px_h);
    int ascent = 0, descent = 0, line_gap = 0;
    stbtt_GetFontVMetrics(&ttf, &ascent, &descent, &line_gap);
    int baseline = y + (int)(ascent * scale);
    float cx = (float)x;

    for (const char *p = s; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch < 32 || ch > 126) continue;

        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&ttf, ch, &adv, &lsb);
        if (max_w > 0 && cx + adv * scale > (float)(x + max_w)) break;

        int x0, y0, x1, y1;
        stbtt_GetCodepointBitmapBox(&ttf, ch, scale, scale, &x0, &y0, &x1, &y1);
        int bw = x1 - x0;
        int bh = y1 - y0;
        if (bw > 0 && bh > 0 && bw < 128 && bh < 128) {
            uint8_t bmp[128 * 128];
            stbtt_MakeCodepointBitmap(&ttf, bmp, bw, bh, bw, scale, scale, ch);
            for (int row = 0; row < bh; row++) {
                int py = baseline + y0 + row;
                if (py < 0 || py >= SCREEN_H) continue;
                for (int col = 0; col < bw; col++) {
                    int px = (int)cx + x0 + col;
                    if (px < 0 || px >= SCREEN_W) continue;
                    uint8_t a = bmp[row * bw + col];
                    if (a == 0) continue;
                    uint8_t *dst = canvas + (py * SCREEN_W + px) * 3;
                    dst[0] = (uint8_t)((r * a + dst[0] * (255 - a)) / 255);
                    dst[1] = (uint8_t)((g * a + dst[1] * (255 - a)) / 255);
                    dst[2] = (uint8_t)((b * a + dst[2] * (255 - a)) / 255);
                }
            }
        }
        cx += adv * scale;
    }
}

static void draw_wii_btn(int x, int y, int w, int h, const char *label, bool hover, bool accent) {
    if (accent) {
        fill_vgrad(x, y, w, h, hover ? 72 : 34, hover ? 205 : 184, hover ? 255 : 242, 0, 148, 218);
        stroke_rect(x, y, w, h, 2, hover ? 255 : 0, hover ? 255 : 96, hover ? 255 : 164);
        draw_ttf(x + (w / 2) - 6, y + 6, 18.0f, label, w - 8, 255, 255, 255);
    } else {
        fill_vgrad(x, y, w, h, 252, 254, 255, hover ? 204 : 220, hover ? 236 : 228, hover ? 252 : 238);
        stroke_rect(x, y, w, h, 2, hover ? 0 : 88, hover ? 174 : 108, hover ? 239 : 132);
        draw_ttf(x + (w / 2) - 6, y + 6, 18.0f, label, w - 8, 28, 38, 52);
    }
}

static void draw_cursor(int x, int y) {
    /* Draw real Wii pointer hand (alpha-blended, hotspot near top-left fingertip) */
    int ox = x - 18;
    int oy = y - 10;
    for (int row = 0; row < WII_CURSOR_H; row++) {
        int py = oy + row;
        if (py < 0 || py >= SCREEN_H) continue;
        for (int col = 0; col < WII_CURSOR_W; col++) {
            int px = ox + col;
            if (px < 0 || px >= SCREEN_W) continue;
            const uint8_t *s = WII_CURSOR_RGBA + (row * WII_CURSOR_W + col) * 4;
            uint8_t a = s[3];
            if (a == 0) continue;
            uint8_t *d = canvas + (py * SCREEN_W + px) * 3;
            d[0] = (uint8_t)((s[0] * a + d[0] * (255 - a)) / 255);
            d[1] = (uint8_t)((s[1] * a + d[1] * (255 - a)) / 255);
            d[2] = (uint8_t)((s[2] * a + d[2] * (255 - a)) / 255);
        }
    }
}

static void render_screen(void) {
    /* Glossy classic Wii silver/white toolbar */
    fill_vgrad(0, 0, SCREEN_W, BAR_H - 3, 244, 247, 251, 212, 222, 234);
    fill_rect(0, BAR_H - 3, SCREEN_W, 3, 0, 174, 239);

    bool h_back = (ptr_y < BAR_H && ptr_x >= 8   && ptr_x <= 46);
    bool h_fwd  = (ptr_y < BAR_H && ptr_x >= 50  && ptr_x <= 88);
    bool h_rel  = (ptr_y < BAR_H && ptr_x >= 92  && ptr_x <= 130);
    bool h_url  = (ptr_y < BAR_H && ptr_x >= 136 && ptr_x <= 582);
    bool h_home = (ptr_y < BAR_H && ptr_x >= 588 && ptr_x <= 632);

    draw_wii_btn(8,   6, 38, 30, "<", h_back, false);
    draw_wii_btn(50,  6, 38, 30, ">", h_fwd,  false);
    draw_wii_btn(92,  6, 38, 30, "R", h_rel,  false);

    /* Outlined white Wii address bar */
    fill_rect(136, 6, 446, 30, 255, 255, 255);
    if (url_mode) {
        stroke_rect(136, 6, 446, 30, 2, 0, 174, 239);
        draw_ttf(146, 12, 16.0f, input_buf, 426, 20, 32, 48);
    } else {
        stroke_rect(136, 6, 446, 30, 2, h_url ? 0 : 88, h_url ? 174 : 108, h_url ? 239 : 132);
        draw_ttf(146, 12, 16.0f, current_url, 426, 32, 44, 60);
    }

    draw_wii_btn(588, 6, 44, 30, "H", h_home, true);

    if (has_page) {
        memcpy(canvas + BAR_H * SCREEN_W * 3, page_rgb, SCREEN_W * VIEW_H * 3);
        stroke_rect(0, BAR_H, SCREEN_W, VIEW_H, 2, 0, 174, 239);
    } else {
        /* Clean Wii Menu light gradient backdrop with outlined info cards */
        fill_vgrad(0, BAR_H, SCREEN_W, VIEW_H, 240, 244, 249, 214, 224, 236);
        fill_rect(64, 98, 512, 280, 255, 255, 255);
        stroke_rect(64, 98, 512, 280, 3, 0, 174, 239);

        draw_ttf(106, 124, 36.0f, "WiiBrowser27", 440, 0, 162, 228);
        draw_ttf(108, 168, 15.0f, "v0.2.4  -  Wii Internet Channel Style", 420, 100, 116, 139);

        /* Outlined status box */
        fill_rect(104, 204, 432, 44, 248, 250, 252);
        stroke_rect(104, 204, 432, 44, 2, 100, 116, 139);
        draw_ttf(118, 215, 20.0f, status_msg, 404, 30, 41, 59);

        /* Outlined server box */
        fill_rect(104, 260, 432, 36, 248, 250, 252);
        stroke_rect(104, 260, 432, 36, 2, 148, 163, 184);
        char sline[160];
        snprintf(sline, sizeof(sline), "Server: %s:%d", server_host, server_port);
        draw_ttf(118, 270, 16.0f, sline, 404, 51, 65, 85);

        draw_ttf(108, 314, 14.0f, "Point & [A]: Click   D-Pad: Scroll   [-]: Flip V   [1]: Flip H   [HOME]: Exit", 440, 71, 85, 105);
    }

    draw_cursor(ptr_x, ptr_y);

    uint32_t *fb = xfb[fb_idx];
    for (int y = 0; y < SCREEN_H; y++) {
        int sy = flip_v ? (SCREEN_H - 1 - y) : y;
        uint32_t *dst = fb + y * (SCREEN_W / 2);
        const uint8_t *row = canvas + sy * SCREEN_W * 3;
        for (int x = 0; x < SCREEN_W; x += 2) {
            int sx1 = flip_h ? (SCREEN_W - 1 - x) : x;
            int sx2 = flip_h ? (SCREEN_W - 2 - x) : (x + 1);
            const uint8_t *p1 = row + sx1 * 3;
            const uint8_t *p2 = row + sx2 * 3;
            int r1 = p1[0], g1 = p1[1], b1 = p1[2];
            int r2 = p2[0], g2 = p2[1], b2 = p2[2];
            int y1 = (299 * r1 + 587 * g1 + 114 * b1) / 1000;
            int y2 = (299 * r2 + 587 * g2 + 114 * b2) / 1000;
            int r = (r1 + r2) >> 1, g = (g1 + g2) >> 1, b = (b1 + b2) >> 1;
            int cb = ((-169 * r - 331 * g + 500 * b) / 1000) + 128;
            int cr = ((500 * r - 419 * g - 81 * b) / 1000) + 128;
            if (y1 < 16) y1 = 16; else if (y1 > 235) y1 = 235;
            if (y2 < 16) y2 = 16; else if (y2 > 235) y2 = 235;
            if (cb < 16) cb = 16; else if (cb > 240) cb = 240;
            if (cr < 16) cr = 16; else if (cr > 240) cr = 240;
            dst[x / 2] = ((uint32_t)y1 << 24) | ((uint32_t)cb << 16) | ((uint32_t)y2 << 8) | (uint32_t)cr;
        }
    }

    VIDEO_SetNextFramebuffer(fb);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    fb_idx ^= 1;
}

static void load_server_cfg(void) {
    const char *paths[] = {
        "sd:/apps/wiibrowser27/server.cfg",
        "usb:/apps/wiibrowser27/server.cfg",
    };
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(paths[i], "r");
        if (!f) continue;
        char line[256] = {0};
        if (fgets(line, sizeof(line), f)) {
            char *p = line;
            while (*p && isspace((unsigned char)*p)) p++;
            char *end = p + strlen(p);
            while (end > p && isspace((unsigned char)end[-1])) *--end = '\0';
            if (strncmp(p, "http://", 7) == 0) p += 7;
            else if (strncmp(p, "https://", 8) == 0) p += 8;
            char *slash = strchr(p, '/');
            if (slash) *slash = '\0';
            char *colon = strchr(p, ':');
            if (colon) {
                *colon = '\0';
                server_port = atoi(colon + 1);
                if (server_port <= 0) server_port = 80;
            } else {
                server_port = 80;
            }
            strncpy(server_host, p, sizeof(server_host) - 1);
            server_host[sizeof(server_host) - 1] = '\0';
            fclose(f);
            return;
        }
        fclose(f);
    }
}

static void url_encode(const char *src, char *dst, size_t dst_len) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 4 < dst_len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[j++] = (char)c;
        } else {
            dst[j++] = '%';
            dst[j++] = hex[(c >> 4) & 0xF];
            dst[j++] = hex[c & 0xF];
        }
    }
    dst[j] = '\0';
}

static int open_tcp_socket(void) {
    int sock = -1;
    for (int attempt = 0; attempt < 3; attempt++) {
        sock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        if (sock >= 0) return sock;
        if (attempt == 0) if_config(NULL, NULL, NULL, true, 10);
        usleep(150000);
    }
    return sock;
}

static bool http_fetch_frame(const char *path) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)server_port);

    uint32_t ip = inet_addr(server_host);
    if (ip != INADDR_NONE) {
        addr.sin_addr.s_addr = ip;
    } else {
        struct hostent *he = net_gethostbyname(server_host);
        if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
            snprintf(status_msg, sizeof(status_msg), "DNS failed: %.70s", server_host);
            return false;
        }
        memcpy(&addr.sin_addr, he->h_addr_list[0], (size_t)he->h_length);
    }

    int sock = open_tcp_socket();
    if (sock < 0) {
        snprintf(status_msg, sizeof(status_msg), "Socket error %d", sock);
        return false;
    }

    if (net_connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        net_close(sock);
        strcpy(status_msg, "Connect failed");
        return false;
    }

    char req[512];
    int rlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.0\r\nHost: %s:%d\r\nConnection: close\r\n\r\n",
                        path, server_host, server_port);
    net_write(sock, req, rlen);

    uint8_t *buf = (uint8_t *)malloc(MAX_JPEG);
    if (!buf) {
        net_close(sock);
        strcpy(status_msg, "Out of memory");
        return false;
    }

    int total = 0;
    while (total < MAX_JPEG - 1) {
        int n = net_read(sock, buf + total, MAX_JPEG - 1 - total);
        if (n <= 0) break;
        total += n;
    }
    net_close(sock);
    buf[total] = '\0';

    char *hdr_end = strstr((char *)buf, "\r\n\r\n");
    if (!hdr_end) {
        free(buf);
        strcpy(status_msg, "Bad HTTP reply");
        return false;
    }

    *hdr_end = '\0';
    char *uh = strstr((char *)buf, "X-WiiBrowser-URL: ");
    if (!uh) uh = strstr((char *)buf, "x-wiibrowser-url: ");
    if (uh) {
        uh += 18;
        char *eol = strstr(uh, "\r\n");
        if (eol) *eol = '\0';
        if (*uh) strncpy(current_url, uh, sizeof(current_url) - 1);
    }

    uint8_t *body = (uint8_t *)(hdr_end + 4);
    int body_len = total - (int)(body - buf);
    if (body_len < 100) {
        free(buf);
        strcpy(status_msg, "Empty frame");
        return false;
    }

    int w = 0, h = 0, comp = 0;
    unsigned char *pix = stbi_load_from_memory(body, body_len, &w, &h, &comp, 3);
    free(buf);
    if (!pix) {
        strcpy(status_msg, "JPEG decode error");
        return false;
    }

    int cw = (w < SCREEN_W) ? w : SCREEN_W;
    int ch = (h < VIEW_H) ? h : VIEW_H;
    memset(page_rgb, 240, sizeof(page_rgb));
    /* stbi_load_from_memory outputs bottom-up rows on big-endian Wii; flip Y so pages render upright */
    for (int y = 0; y < ch; y++) {
        memcpy(page_rgb + y * SCREEN_W * 3, pix + (ch - 1 - y) * w * 3, (size_t)cw * 3);
    }
    stbi_image_free(pix);
    has_page = true;
    dirty_frame = true;
    return true;
}

static void handle_click(int x, int y) {
    if (y < BAR_H) {
        if (x >= 8 && x <= 46) {
            http_fetch_frame("/back");
        } else if (x >= 50 && x <= 88) {
            http_fetch_frame("/forward");
        } else if (x >= 92 && x <= 130) {
            http_fetch_frame("/reload");
        } else if (x >= 136 && x <= 582) {
            url_mode = true;
            strncpy(input_buf, current_url, sizeof(input_buf) - 1);
            dirty_frame = true;
        } else if (x >= 588 && x <= 632) {
            http_fetch_frame("/nav?url=");
        }
        return;
    }

    url_mode = false;
    char req[128];
    snprintf(req, sizeof(req), "/click?x=%d&y=%d", x, y - BAR_H);
    http_fetch_frame(req);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    VIDEO_Init();
    WPAD_Init();
    WPAD_SetDataFormat(WPAD_CHAN_0, WPAD_FMT_BTNS_ACC_IR);
    WPAD_SetVRes(WPAD_CHAN_0, SCREEN_W, SCREEN_H);
    PAD_Init();
    KEYBOARD_Init(NULL);
    fatInitDefault();

    rmode = VIDEO_GetPreferredMode(NULL);
    xfb[0] = (uint32_t *)MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    xfb[1] = (uint32_t *)MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();

    if ((size_t)(font_ttf_end - font_ttf) > 0 && stbtt_InitFont(&ttf, font_ttf, 0)) {
        font_ok = true;
    }

    load_server_cfg();
    render_screen();

    if (if_config(NULL, NULL, NULL, true, 15) >= 0) {
        strcpy(status_msg, "Loading start page...");
        render_screen();
        http_fetch_frame("/frame");
    } else {
        strcpy(status_msg, "Wi-Fi init failed");
    }

    for (;;) {
        WPAD_ScanPads();
        PAD_ScanPads();

        ir_t ir;
        WPAD_IR(WPAD_CHAN_0, &ir);
        if (ir.valid) {
            ptr_x = (int)ir.x;
            ptr_y = (int)ir.y;
            if (ptr_x < 0) ptr_x = 0; else if (ptr_x >= SCREEN_W) ptr_x = SCREEN_W - 1;
            if (ptr_y < 0) ptr_y = 0; else if (ptr_y >= SCREEN_H) ptr_y = SCREEN_H - 1;
        }

        uint32_t wdown = WPAD_ButtonsDown(WPAD_CHAN_0);
        uint32_t gdown = PAD_ButtonsDown(0);

        if ((wdown & WPAD_BUTTON_HOME) || (gdown & PAD_BUTTON_START)) break;

        if ((wdown & WPAD_BUTTON_PLUS) || (gdown & PAD_BUTTON_Y)) {
            url_mode = !url_mode;
            if (url_mode) strncpy(input_buf, current_url, sizeof(input_buf) - 1);
            dirty_frame = true;
        }
        if (wdown & WPAD_BUTTON_MINUS) {
            flip_v = !flip_v;
            dirty_frame = true;
        }
        if (wdown & WPAD_BUTTON_1) {
            flip_h = !flip_h;
            dirty_frame = true;
        }

        if (wdown & WPAD_BUTTON_2) {
            /* Grab fresh screenshot for dynamic overlays/dialogs without reloading the page */
            http_fetch_frame("/frame");
        }
        if (wdown & WPAD_BUTTON_A || gdown & PAD_BUTTON_A) {
            handle_click(ptr_x, ptr_y);
        }
        if (wdown & WPAD_BUTTON_B || gdown & PAD_BUTTON_B) {
            if (url_mode) {
                url_mode = false;
                dirty_frame = true;
            } else {
                http_fetch_frame("/back");
            }
        }
        if (wdown & WPAD_BUTTON_UP || gdown & PAD_BUTTON_UP) {
            http_fetch_frame("/scroll?dy=-220");
        }
        if (wdown & WPAD_BUTTON_DOWN || gdown & PAD_BUTTON_DOWN) {
            http_fetch_frame("/scroll?dy=220");
        }

        keyboard_event ke;
        while (KEYBOARD_GetEvent(&ke) > 0) {
            if (ke.type != KEYBOARD_PRESSED) continue;
            if (ke.symbol == KS_Return) {
                if (url_mode) {
                    char enc[MAX_URL * 3];
                    char path[MAX_URL * 3 + 32];
                    url_encode(input_buf, enc, sizeof(enc));
                    snprintf(path, sizeof(path), "/nav?url=%s", enc);
                    url_mode = false;
                    http_fetch_frame(path);
                } else {
                    http_fetch_frame("/key?name=Enter");
                }
            } else if (ke.symbol == KS_BackSpace) {
                if (url_mode) {
                    size_t l = strlen(input_buf);
                    if (l > 0) input_buf[l - 1] = '\0';
                    dirty_frame = true;
                } else {
                    http_fetch_frame("/key?name=Backspace");
                }
            } else if (ke.symbol == KS_Escape) {
                url_mode = false;
                dirty_frame = true;
            } else if (ke.symbol >= 32 && ke.symbol <= 126) {
                if (url_mode) {
                    size_t l = strlen(input_buf);
                    if (l + 1 < sizeof(input_buf)) {
                        input_buf[l] = (char)ke.symbol;
                        input_buf[l + 1] = '\0';
                        dirty_frame = true;
                    }
                } else {
                    char ch[2] = { (char)ke.symbol, '\0' };
                    char enc[8];
                    char path[64];
                    url_encode(ch, enc, sizeof(enc));
                    snprintf(path, sizeof(path), "/type?text=%s&enter=0", enc);
                    http_fetch_frame(path);
                }
            }
        }

        if (dirty_frame || ir.valid) {
            render_screen();
            dirty_frame = false;
        } else {
            VIDEO_WaitVSync();
        }
    }

    return 0;
}
