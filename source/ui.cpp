#include "ui.hpp"
#include "qrcode.hpp"
#include "font8x8.hpp"
#include "icon_data.hpp"
#include <string.h>
#include <stdio.h>
#include <string>

// Switch framebuffer with framebufferMakeLinear stores pixels right-to-left
// Fix by flipping x in setPixel
#define FLIP_X(x) (FB_WIDTH - 1 - (x))

UI::UI() {
    consoleExit(NULL);
    framebufferCreate(&m_fb, nwindowGetDefault(), FB_WIDTH, FB_HEIGHT,
                      PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&m_fb);
}

UI::~UI() {
    framebufferClose(&m_fb);
}

void UI::clear(u32 color) {
    int n = FB_WIDTH * FB_HEIGHT;
    for (int i = 0; i < n; i++) m_buf[i] = color;
}

void UI::drawRect(int x, int y, int w, int h, u32 color) {
    for (int dy = 0; dy < h; dy++)
        for (int dx = 0; dx < w; dx++)
            setPixel(x + dx, y + dy, color);
}

// Draw text — font is drawn left-to-right but setPixel flips x internally
void UI::drawText(const std::string& text, int x, int y, u32 color, int scale) {
    int cx = x;
    for (char c : text) {
        if (c < 32 || c > 126) { cx += (8*scale + scale); continue; }
        const uint8_t* glyph = FONT8x8[(int)(c - 32)];
        for (int row = 0; row < 8; row++) {
            for (int col = 0; col < 8; col++) {
                if (glyph[row] & (1 << col)) {
                    for (int sy = 0; sy < scale; sy++)
                        for (int sx = 0; sx < scale; sx++)
                            setPixel(cx + col*scale + sx, y + row*scale + sy, color);
                }
            }
        }
        cx += 8*scale + scale;
    }
}

// Text width in pixels
int UI::textWidth(const std::string& text, int scale) {
    return (int)text.size() * (8*scale + scale);
}

void UI::drawTextCentered(const std::string& text, int y, u32 color, int scale) {
    int w = textWidth(text, scale);
    drawText(text, (FB_WIDTH - w) / 2, y, color, scale);
}

void UI::drawTextRight(const std::string& text, int rx, int y, u32 color, int scale) {
    int w = textWidth(text, scale);
    drawText(text, rx - w, y, color, scale);
}

void UI::drawIcon(int x, int y) {
    for (int iy = 0; iy < ICON_H; iy++)
        for (int ix = 0; ix < ICON_W; ix++)
            setPixel(x + ix, y + iy, ICON_DATA[iy * ICON_W + ix]);
}

void UI::drawQR(const std::string& url, int originX, int originY, int moduleSize) {
    QR::Mat m;
    if (!QR::build(url, m)) return;

    int border = 3;
    int totalPx = (m.N + border*2) * moduleSize;
    int ox = (originX < 0) ? (FB_WIDTH - totalPx) / 2 : originX;

    drawRect(ox, originY, totalPx, totalPx, COL_WHITE);
    for (int y = 0; y < m.N; y++)
        for (int x = 0; x < m.N; x++)
            drawRect(ox + (x+border)*moduleSize, originY + (y+border)*moduleSize,
                     moduleSize, moduleSize, m.get(x,y) ? COL_BLACK : COL_WHITE);
}

void UI::present() {
    framebufferEnd(&m_fb);
}

void UI::drawInfo(const std::string& ip, int port, int mediaCount, bool pinEnabled) {
    m_buf = (u32*)framebufferBegin(&m_fb, &m_stride);
    clear(COL_BG);

    bool networkAvailable = !ip.empty();
    std::string url = networkAvailable
        ? "http://" + ip + ":" + std::to_string(port)
        : "";
    char countStr[32];
    snprintf(countStr, sizeof(countStr), "%d", mediaCount);

    // ── Header bar ────────────────────────────────────────────────────────
    int hdrH = 80;
    drawRect(0, 0, FB_WIDTH, hdrH, COL_SURFACE);
    drawRect(0, hdrH-1, FB_WIDTH, 1, COL_BORDER);

    // App icon — centered in header
    drawIcon((FB_WIDTH - ICON_W) / 2, (hdrH - ICON_H) / 2);

    // ── Centered single-column layout ────────────────────────────────────
    int qrSize = 9; // 27 modules * 9px = 243px QR
    int qrTotalPx = (21 + 6) * qrSize; // 243px

    int contentY = hdrH + 30;

    int divW = 600;
    int contentBottom;
    if (networkAvailable) {
        drawTextCentered("Open the URL in your browser", contentY, COL_MUTED, 2);
        drawTextCentered(url, contentY + 32, COL_ACCENT, 2);
        drawTextCentered("Use http://  -  phones often rewrite this to https", contentY + 58, COL_MUTED, 2);
        drawRect((FB_WIDTH - divW) / 2, contentY + 84, divW, 1, COL_BORDER);
        drawTextCentered("or scan the QR code", contentY + 96, COL_MUTED, 2);

        int qrY = contentY + 128;
        drawQR(url, -1, qrY, qrSize);
        contentBottom = qrY + qrTotalPx;
    } else {
        drawTextCentered("Waiting for network", contentY + 70, COL_TEXT, 3);
        drawTextCentered("Connect the Switch to Wi-Fi to start sharing", contentY + 112, COL_MUTED, 2);
        contentBottom = contentY + 220;
    }

    // Media count — vertically centered between QR bottom and footer
    int footerTop = FB_HEIGHT - 50;
    // Block height: divider + label + count + PIN status
    int blockH = 112;
    int blockTop = contentBottom + (footerTop - contentBottom - blockH) / 2;
    drawRect((FB_WIDTH - divW) / 2, blockTop, divW, 1, COL_BORDER);
    drawTextCentered("Media files found", blockTop + 14, COL_MUTED, 2);
    drawTextCentered(countStr, blockTop + 40, COL_TEXT, 5);
    drawTextCentered(pinEnabled ? "Browser delete PIN is on" : "Press [X] to set a delete PIN",
                     blockTop + 86, pinEnabled ? COL_ACCENT : COL_MUTED, 2);

    // ── Bottom bar ────────────────────────────────────────────────────────
    int barY = FB_HEIGHT - 50;
    drawRect(0, barY, FB_WIDTH, 1, COL_BORDER);
    drawRect(0, barY + 1, FB_WIDTH, FB_HEIGHT - barY - 1, COL_SURFACE);

    drawTextCentered("[Y] rescan    [X] PIN    [+] exit", barY + 8, COL_MUTED, 2);
    drawTextCentered("NXShare v1.9.0  ---  by musebrot <3", barY + 30, COL_DIM, 2);

    present();
}

void UI::drawScanning() {
    m_buf = (u32*)framebufferBegin(&m_fb, &m_stride);
    clear(COL_BG);
    drawTextCentered("Scanning album...", FB_HEIGHT / 2 - 24, COL_TEXT, 3);
    drawTextCentered("Looking for new screenshots and videos", FB_HEIGHT / 2 + 20, COL_MUTED, 2);
    present();
}

void UI::drawNotice(const std::string& title, const std::string& detail) {
    m_buf = (u32*)framebufferBegin(&m_fb, &m_stride);
    clear(COL_BG);
    drawTextCentered(title, FB_HEIGHT / 2 - 24, COL_TEXT, 3);
    drawTextCentered(detail, FB_HEIGHT / 2 + 20, COL_MUTED, 2);
    present();
}
