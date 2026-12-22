/*
 * WiiBrowser27 v0.1.0
 * Proxy-rendered modern web browser for Nintendo Wii.
 *
 * Streams baseline JPEGs (640x436) from server/server.py (Playwright/Chromium)
 * and renders a 44px toolbar + Wii Remote IR cursor + USB keyboard support
 * directly into the Wii 640x480 XFB framebuffer.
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

#define SCREEN_W    640
#define SCREEN_H    480
#define BAR_H       44
#define VIEW_H      (SCREEN_H - BAR_H)
#define MAX_JPEG    (768 * 1024)
#define MAX_URL     256

static GXRModeObj *rmode = NULL;
static uint32_t *xfb[2] = { NULL, NULL };
static int fb_idx = 0;

/* Backbuffer in RGB24 for fast toolbar + cursor compositing */
static uint8_t page_rgb[SCREEN_W * VIEW_H * 3];
static bool has_page = false;

static char server_host[128] = "192.168.1.11";
static int  server_port = 8090;
static char current_url[MAX_URL] = "https://lite.duckduckgo.com/lite/";
static char input_buf[MAX_URL] = "";
static char status_msg[96] = "Connecting...";
static bool url_mode = false;
static bool dirty_frame = true;

static int ptr_x = SCREEN_W / 2;
static int ptr_y = SCREEN_H / 2;

/* Tiny 5x7 uppercase/ASCII font helper (subset covering URLs & UI labels) */
typedef struct { char c; uint8_t r[7]; } Glyph5x7;
static const Glyph5x7 FONT[] = {
    {' ',{0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    {'<',{0x02,0x04,0x08,0x10,0x08,0x04,0x02}},
    {'>',{0x08,0x04,0x02,0x01,0x02,0x04,0x08}},
    {'.',{0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
    {',',{0x00,0x00,0x00,0x00,0x04,0x04,0x08}},
    {':',{0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}},
    {'/',{0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
    {'-',{0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
    {'_',{0x00,0x00,0x00,0x00,0x00,0x00,0x1F}},
    {'?',{0x0E,0x11,0x01,0x02,0x04,0x00,0x04}},
    {'=',{0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}},
    {'&',{0x0C,0x12,0x14,0x08,0x15,0x12,0x0D}},
    {'+',{0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
    {'!',{0x04,0x04,0x04,0x04,0x04,0x00,0x04}},
    {'(',{0x02,0x04,0x08,0x08,0x08,0x04,0x02}},
    {')',{0x08,0x04,0x02,0x02,0x02,0x04,0x08}},
    {'0',{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
    {'1',{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
    {'2',{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},
    {'3',{0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
    {'4',{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
    {'5',{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
    {'6',{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
    {'7',{0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8',{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
    {'9',{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
    {'A',{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'B',{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
    {'C',{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
    {'D',{0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
    {'E',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
    {'F',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
    {'G',{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
    {'H',{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'I',{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
    {'J',{0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
    {'K',{0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
    {'L',{0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'M',{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
    {'N',{0x11,0x11,0x19,0x15,0x13,0x11,0x11}},
    {'O',{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'P',{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
    {'Q',{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}},
    {'R',{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
    {'S',{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
    {'T',{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U',{0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'V',{0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
    {'W',{0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
    {'X',{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
    {'Y',{0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
    {'Z',{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
};

static inline uint32_t rgb_to_ycbycr(uint8_t r1, uint8_t g1, uint8_t b1,
                                     uint8_t r2, uint8_t g2, uint8_t b2) {
    int y1 = (299 * r1 + 587 * g1 + 114 * b1) / 1000;
    int y2 = (299 * r2 + 587 * g2 + 114 * b2) / 1000;
    int r = (r1 + r2) >> 1;
    int g = (g1 + g2) >> 1;
    int b = (b1 + b2) >> 1;
    int cb = ((-169 * r - 331 * g + 500 * b) / 1000) + 128;
    int cr = ((500 * r - 419 * g - 81 * b) / 1000) + 128;
    if (y1 < 16) y1 = 16; else if (y1 > 235) y1 = 235;
    if (y2 < 16) y2 = 16; else if (y2 > 235) y2 = 235;
    if (cb < 16) cb = 16; else if (cb > 240) cb = 240;
    if (cr < 16) cr = 16; else if (cr > 240) cr = 240;
    return ((uint32_t)y1 << 24) | ((uint32_t)cb << 16) | ((uint32_t)y2 << 8) | (uint32_t)cr;
}

static void put_rect(uint32_t *fb, int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCREEN_W) w = SCREEN_W - x;
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    if (w <= 0 || h <= 0) return;

    int x0 = x & ~1;
    int x1 = (x + w + 1) & ~1;
    uint32_t col = rgb_to_ycbycr(r, g, b, r, g, b);
    for (int py = y; py < y + h; py++) {
        uint32_t *row = fb + py * (SCREEN_W / 2);
        for (int px = x0; px < x1; px += 2) {
            row[px / 2] = col;
        }
    }
}

static const uint8_t *find_glyph(char ch) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    size_t n = sizeof(FONT) / sizeof(FONT[0]);
    for (size_t i = 0; i < n; i++) {
        if (FONT[i].c == ch) return FONT[i].r;
    }
    return FONT[0].r;
}

static void draw_text(uint32_t *fb, int x, int y, const char *s, uint8_t r, uint8_t g, uint8_t b, int scale) {
    int cx = x;
    while (*s && cx + 6 * scale < SCREEN_W) {
        const uint8_t *gph = find_glyph(*s);
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (gph[row] & (1 << (4 - col))) {
                    put_rect(fb, cx + col * scale, y + row * scale, scale, scale, r, g, b);
                }
            }
        }
        cx += 6 * scale;
        s++;
    }
}

static void draw_cursor(uint32_t *fb, int x, int y) {
    put_rect(fb, x - 1, y - 1, 10, 10, 0, 0, 0);
    put_rect(fb, x, y, 8, 8, 255, 255, 255);
    put_rect(fb, x + 2, y + 2, 4, 4, 59, 130, 246);
}

static void render_screen(void) {
    uint32_t *fb = xfb[fb_idx];

    /* Top toolbar background */
    put_rect(fb, 0, 0, SCREEN_W, BAR_H, 24, 24, 30);
    put_rect(fb, 0, BAR_H - 1, SCREEN_W, 1, 60, 64, 78);

    /* Buttons: < [8..44], > [48..84], R [88..124], URL [130..582], H [588..632] */
    put_rect(fb, 8,   7, 36, 30, 44, 48, 60);
    draw_text(fb, 21, 15, "<", 240, 240, 245, 2);

    put_rect(fb, 48,  7, 36, 30, 44, 48, 60);
    draw_text(fb, 61, 15, ">", 240, 240, 245, 2);

    put_rect(fb, 88,  7, 36, 30, 44, 48, 60);
    draw_text(fb, 101, 15, "R", 240, 240, 245, 2);

    /* URL bar */
    if (url_mode) {
        put_rect(fb, 130, 7, 452, 30, 14, 20, 34);
        put_rect(fb, 130, 7, 452, 2, 59, 130, 246);
        put_rect(fb, 130, 35, 452, 2, 59, 130, 246);
        draw_text(fb, 138, 17, input_buf, 255, 255, 255, 1);
    } else {
        put_rect(fb, 130, 7, 452, 30, 36, 38, 48);
        draw_text(fb, 138, 17, current_url, 210, 218, 230, 1);
    }

    put_rect(fb, 588, 7, 44, 30, 59, 130, 246);
    draw_text(fb, 604, 15, "H", 255, 255, 255, 2);

    /* Web viewport */
    if (has_page) {
        for (int y = 0; y < VIEW_H; y++) {
            uint32_t *dst = fb + (BAR_H + y) * (SCREEN_W / 2);
            const uint8_t *src = page_rgb + y * SCREEN_W * 3;
            for (int x = 0; x < SCREEN_W; x += 2) {
                dst[x / 2] = rgb_to_ycbycr(
                    src[0], src[1], src[2],
                    src[3], src[4], src[5]
                );
                src += 6;
            }
        }
    } else {
        put_rect(fb, 0, BAR_H, SCREEN_W, VIEW_H, 16, 18, 24);
        draw_text(fb, 40, 120, "WIIBROWSER27", 59, 130, 246, 3);
        draw_text(fb, 40, 170, status_msg, 220, 225, 235, 2);
        char sline[160];
        snprintf(sline, sizeof(sline), "SERVER: %s:%d", server_host, server_port);
        draw_text(fb, 40, 220, sline, 150, 160, 180, 1);
        draw_text(fb, 40, 250, "EDIT SD:/APPS/WIIBROWSER27/SERVER.CFG TO CHANGE", 130, 140, 160, 1);
        draw_text(fb, 40, 280, "PRESS [+] FOR URL / SEARCH, [A] TO CLICK, [HOME] TO EXIT", 130, 140, 160, 1);
    }

    draw_cursor(fb, ptr_x, ptr_y);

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

static bool http_fetch_frame(const char *path) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)server_port);

    struct hostent *he = net_gethostbyname(server_host);
    if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
        snprintf(status_msg, sizeof(status_msg), "DNS FAILED: %s", server_host);
        return false;
    }
    memcpy(&addr.sin_addr, he->h_addr_list[0], (size_t)he->h_length);

    int sock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (sock < 0) {
        snprintf(status_msg, sizeof(status_msg), "SOCKET ERROR %d", sock);
        return false;
    }

    if (net_connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        net_close(sock);
        snprintf(status_msg, sizeof(status_msg), "CONNECT FAILED");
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
        snprintf(status_msg, sizeof(status_msg), "OUT OF MEMORY");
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
        snprintf(status_msg, sizeof(status_msg), "BAD HTTP REPLY");
        return false;
    }

    /* Extract optional X-WiiBrowser-URL header */
    *hdr_end = '\0';
    char *uh = strstr((char *)buf, "X-WiiBrowser-URL: ");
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
        snprintf(status_msg, sizeof(status_msg), "EMPTY FRAME");
        return false;
    }

    int w = 0, h = 0, comp = 0;
    unsigned char *pix = stbi_load_from_memory(body, body_len, &w, &h, &comp, 3);
    free(buf);
    if (!pix) {
        snprintf(status_msg, sizeof(status_msg), "JPEG DECODE ERROR");
        return false;
    }

    /* Copy / crop to 640x436 RGB24 */
    int cw = (w < SCREEN_W) ? w : SCREEN_W;
    int ch = (h < VIEW_H) ? h : VIEW_H;
    memset(page_rgb, 16, sizeof(page_rgb));
    for (int y = 0; y < ch; y++) {
        memcpy(page_rgb + y * SCREEN_W * 3, pix + y * w * 3, (size_t)cw * 3);
    }
    stbi_image_free(pix);
    has_page = true;
    dirty_frame = true;
    return true;
}

static void handle_click(int x, int y) {
    if (y < BAR_H) {
        if (x >= 8 && x <= 44) {
            http_fetch_frame("/back");
        } else if (x >= 48 && x <= 84) {
            http_fetch_frame("/forward");
        } else if (x >= 88 && x <= 124) {
            http_fetch_frame("/reload");
        } else if (x >= 130 && x <= 582) {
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

    load_server_cfg();
    render_screen();

    if (if_config(NULL, NULL, NULL, true, 15) >= 0) {
        strcpy(status_msg, "LOADING HOME...");
        render_screen();
        http_fetch_frame("/frame");
    } else {
        strcpy(status_msg, "WIFI INIT FAILED");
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

        /* USB Keyboard input */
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
