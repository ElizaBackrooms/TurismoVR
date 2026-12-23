#include "turismo/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "render_internal.h"
#include "ui_bitmap_font.h"

namespace turismo {

namespace {

void flipRgbaVertical(RgbaTexture& tex) {
    if (!tex.valid() || tex.height <= 1) {
        return;
    }
    const size_t rowBytes = static_cast<size_t>(tex.width) * 4;
    std::vector<uint8_t> tmp(rowBytes);
    for (int y = 0; y < tex.height / 2; ++y) {
        uint8_t* top = tex.rgba.data() + static_cast<size_t>(y) * rowBytes;
        uint8_t* bot = tex.rgba.data() + static_cast<size_t>(tex.height - 1 - y) * rowBytes;
        std::memcpy(tmp.data(), top, rowBytes);
        std::memcpy(top, bot, rowBytes);
        std::memcpy(bot, tmp.data(), rowBytes);
    }
}

std::string formatLapTimer(double sec) {
    if (sec <= 0.0 || !std::isfinite(sec)) {
        return "--:--.---";
    }
    const int totalMs = static_cast<int>(std::llround(sec * 1000.0));
    const int mins = (totalMs / 60000) % 100;
    const int secs = (totalMs / 1000) % 60;
    const int ms = totalMs % 1000;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d.%03d", mins, secs, ms);
    return buf;
}

using render_internal::blendPixelRgba;
using render_internal::drawCircleRgba;
using render_internal::drawLineRgba;
using render_internal::drawTextRgba;
using render_internal::fillRectRgba;
using render_internal::strokeRectRgba;

void blitRgbaBilinear(RgbaTexture& dst,
                      const RgbaTexture& src,
                      int dstX,
                      int dstY,
                      int dstW,
                      int dstH,
                      float alphaScale = 1.0f) {
    if (!dst.valid() || !src.valid() || dstW <= 0 || dstH <= 0 || alphaScale <= 0.0f) {
        return;
    }
    const int dx0 = std::max(0, -dstX);
    const int dx1 = std::min(dstW, dst.width - dstX);
    const int dy0 = std::max(0, -dstY);
    const int dy1 = std::min(dstH, dst.height - dstY);
    if (dx0 >= dx1 || dy0 >= dy1) {
        return;
    }

    const int spanW = dx1 - dx0;
    std::vector<int> x0Lut(spanW);
    std::vector<int> x1Lut(spanW);
    std::vector<uint32_t> wxLut(spanW);
    for (int i = 0; i < spanW; ++i) {
        const int dx = dx0 + i;
        const float fx = ((static_cast<float>(dx) + 0.5f) / static_cast<float>(dstW)) * static_cast<float>(src.width) - 0.5f;
        const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, src.width - 1);
        x0Lut[i] = x0;
        x1Lut[i] = std::clamp(x0 + 1, 0, src.width - 1);
        const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
        wxLut[i] = static_cast<uint32_t>(std::lround(tx * 256.0f));
    }

    const uint32_t alphaQ = static_cast<uint32_t>(std::lround(std::clamp(alphaScale, 0.0f, 1.0f) * 256.0f));
    const size_t srcStride = static_cast<size_t>(src.width) * 4;
    const size_t dstStride = static_cast<size_t>(dst.width) * 4;

    for (int dy = dy0; dy < dy1; ++dy) {
        const int py = dstY + dy;
        const float fy = ((static_cast<float>(dy) + 0.5f) / static_cast<float>(dstH)) * static_cast<float>(src.height) - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, src.height - 1);
        const int y1 = std::clamp(y0 + 1, 0, src.height - 1);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        const uint32_t wy = static_cast<uint32_t>(std::lround(ty * 256.0f));
        const uint32_t invWy = 256u - wy;

        const uint8_t* srcRow0 = src.rgba.data() + static_cast<size_t>(y0) * srcStride;
        const uint8_t* srcRow1 = src.rgba.data() + static_cast<size_t>(y1) * srcStride;
        uint8_t* dstPtr = dst.rgba.data() + static_cast<size_t>(py) * dstStride + static_cast<size_t>(dstX + dx0) * 4;

        for (int i = 0; i < spanW; ++i, dstPtr += 4) {
            const uint32_t wx = wxLut[i];
            const uint32_t invWx = 256u - wx;
            const uint32_t w00 = invWx * invWy;
            const uint32_t w10 = wx * invWy;
            const uint32_t w01 = invWx * wy;
            const uint32_t w11 = wx * wy;

            const size_t o0 = static_cast<size_t>(x0Lut[i]) * 4;
            const size_t o1 = static_cast<size_t>(x1Lut[i]) * 4;

            const uint32_t aSum = srcRow0[o0 + 3] * w00 + srcRow0[o1 + 3] * w10 + srcRow1[o0 + 3] * w01 + srcRow1[o1 + 3] * w11;
            const uint8_t a = static_cast<uint8_t>(std::min<uint32_t>(255u, (((aSum + 32768u) >> 16) * alphaQ + 128u) >> 8));
            if (a == 0) {
                continue;
            }
            const uint8_t r = static_cast<uint8_t>((srcRow0[o0 + 0] * w00 + srcRow0[o1 + 0] * w10 + srcRow1[o0 + 0] * w01 + srcRow1[o1 + 0] * w11 + 32768u) >> 16);
            const uint8_t g = static_cast<uint8_t>((srcRow0[o0 + 1] * w00 + srcRow0[o1 + 1] * w10 + srcRow1[o0 + 1] * w01 + srcRow1[o1 + 1] * w11 + 32768u) >> 16);
            const uint8_t b = static_cast<uint8_t>((srcRow0[o0 + 2] * w00 + srcRow0[o1 + 2] * w10 + srcRow1[o0 + 2] * w01 + srcRow1[o1 + 2] * w11 + 32768u) >> 16);
            render_internal::blendPixelPtr(dstPtr, {r, g, b, a});
        }
    }
}

void drawSlantedParallelogram(RgbaTexture& tex, int x0, int y0, int w, int h, int slantPx, const ColorRgba8& col) {
    for (int dy = 0; dy < h; ++dy) {
        const int shift = (slantPx * (h - 1 - dy)) / std::max(1, h - 1);
        fillRectRgba(tex, x0 + shift, y0 + dy, w, 1, col);
    }
}

void blitRgbaScaled(RgbaTexture& dst,
                    const RgbaTexture& src,
                    int dstX,
                    int dstY,
                    int dstW,
                    int dstH) {
    blitRgbaBilinear(dst, src, dstX, dstY, dstW, dstH, 1.0f);
}

void drawWrappedTextRgba(RgbaTexture& tex,
                         int x,
                         int y,
                         const std::string& text,
                         int scale,
                         const ColorRgba8& col,
                         int maxWidthPx,
                         int maxLines) {
    if (text.empty() || maxLines <= 0) return;
    const int charW = 6 * scale;
    const int maxChars = std::max(8, maxWidthPx / std::max(1, charW));
    const int lineStep = 7 * scale + std::max(4, scale * 3);

    size_t pos = 0;
    int lineIdx = 0;
    while (pos < text.size() && lineIdx < maxLines) {
        while (pos < text.size() && text[pos] == ' ') ++pos;
        if (pos >= text.size()) break;

        size_t take = std::min(text.size() - pos, static_cast<size_t>(maxChars));
        if (pos + take < text.size() && lineIdx + 1 < maxLines) {
            size_t sp = text.rfind(' ', pos + take);
            if (sp != std::string::npos && sp > pos) {
                take = sp - pos;
            }
        }
        drawTextRgba(tex, x, y + lineIdx * lineStep, text.substr(pos, take), scale, col, maxWidthPx);
        pos += take;
        ++lineIdx;
    }
}

void drawMenuButtonColumn(RgbaTexture& tex,
                          const VrMenuPanelState& menu,
                          int x0,
                          int colWidth,
                          int areaTop,
                          int areaBottom) {
    if (menu.buttons.empty() || colWidth <= 80) return;
    const int btnCount = static_cast<int>(menu.buttons.size());
    const int gap = (btnCount >= 11) ? 7 : 10;
    const int slotH = std::max(44, (areaBottom - areaTop - gap * (btnCount - 1)) / btnCount);
    const int drawH = std::min(106, slotH);

    for (size_t i = 0; i < menu.buttons.size(); ++i) {
        const auto& btn = menu.buttons[i];
        const int y = areaTop + static_cast<int>(i) * (slotH + gap);
        if (y + drawH > areaBottom + 8) {
            break;
        }
        const bool focused = btn.hovered || (static_cast<int>(i) == menu.focusedIndex);
        // Authentic 1997 GT1 metallic charcoal & brushed steel button plates with high-contrast focus
        ColorRgba8 bg = focused ? ColorRgba8{46, 62, 88, 240} : ColorRgba8{14, 18, 28, 214};
        ColorRgba8 border = focused ? ColorRgba8{242, 248, 255, 255}
                                    : (btn.selected ? ColorRgba8{235, 178, 58, 244} : ColorRgba8{102, 118, 144, 218});
        if (!btn.enabled) {
            bg = {18, 20, 26, 185};
            border = {52, 56, 66, 185};
        }

        fillRectRgba(tex, x0, y, colWidth, drawH, bg);
        if (focused) {
            // Crisp top specular highlight & GT1 crimson-blue left strip
            fillRectRgba(tex, x0 + 4, y + 4, colWidth - 8, 3, {195, 224, 255, 155});
            fillRectRgba(tex, x0 + 6, y + 6, 12, (drawH - 12) / 2, {232, 46, 40, 255});
            fillRectRgba(tex, x0 + 6, y + 6 + (drawH - 12) / 2, 12, (drawH - 12) - (drawH - 12) / 2, {38, 128, 242, 255});
        } else if (btn.selected) {
            fillRectRgba(tex, x0 + 6, y + 8, 10, drawH - 16, {248, 190, 56, 255});
        }
        strokeRectRgba(tex, x0, y, colWidth, drawH, focused ? 4 : 2, border);

        const int textX = x0 + (focused || btn.selected ? 30 : 20);
        const int maxTextW = std::max(80, colWidth - (focused || btn.selected ? 44 : 34));
        const int titleScale = (drawH >= 80) ? 4 : 3;
        const bool showSub = (!btn.sublabel.empty() && drawH >= 52);
        const int titleH = 7 * titleScale;
        const int subScale = 2;
        const int subH = 7 * subScale;
        const int subGap = (drawH >= 70) ? 8 : 5;
        const int titleY = showSub
            ? (y + std::max(5, (drawH - (titleH + subGap + subH)) / 2))
            : (y + std::max(4, (drawH - titleH) / 2));

        drawTextRgba(tex, textX, titleY, btn.label, titleScale,
                     btn.enabled ? ColorRgba8{250, 252, 255, 255} : ColorRgba8{135, 142, 152, 255},
                     maxTextW);

        if (showSub) {
            drawTextRgba(tex, textX, titleY + titleH + subGap, btn.sublabel, subScale,
                         focused ? ColorRgba8{175, 232, 255, 255} : ColorRgba8{152, 178, 212, 255},
                         maxTextW);
        }
    }
}

void drawInfoCardRgba(RgbaTexture& tex,
                      int x,
                      int y,
                      int w,
                      int h,
                      const std::string& heading,
                      const std::vector<std::string>& lines,
                      bool highlightPodium) {
    fillRectRgba(tex, x, y, w, h, {14, 20, 32, 242});
    strokeRectRgba(tex, x, y, w, h, 3, {62, 118, 192, 255});
    fillRectRgba(tex, x + 4, y + 4, w - 8, 54, {26, 46, 76, 255});
    fillRectRgba(tex, x + 4, y + 54, (w - 8) / 2, 4, {226, 48, 42, 255});
    fillRectRgba(tex, x + 4 + (w - 8) / 2, y + 54, (w - 8) - (w - 8) / 2, 4, {48, 142, 242, 255});
    drawTextRgba(tex, x + 20, y + 17, heading, 3, {248, 250, 255, 255}, w - 40);

    int curY = y + 72;
    const int maxTextW = w - 44;
    const int textScale = 2;
    const int charW = 6 * textScale;
    const int lineStep = 7 * textScale + 6;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (curY + 34 > y + h - 14) break;
        ColorRgba8 rowBg = (i % 2 == 0) ? ColorRgba8{22, 32, 48, 228} : ColorRgba8{18, 26, 40, 228};
        ColorRgba8 txtCol{226, 238, 252, 255};
        if (highlightPodium) {
            if (i == 0) {
                rowBg = {68, 54, 22, 238};
                txtCol = {255, 228, 122, 255};
            } else if (i == 1) {
                rowBg = {44, 52, 66, 238};
                txtCol = {234, 242, 255, 255};
            } else if (i == 2) {
                rowBg = {58, 38, 26, 238};
                txtCol = {245, 194, 148, 255};
            }
        }
        const int lineChars = std::max(10, maxTextW / charW);
        const int neededLines = std::clamp(
            static_cast<int>((lines[i].size() + static_cast<size_t>(lineChars) - 1) / static_cast<size_t>(lineChars)),
            1, 3);
        const int boxH = neededLines * lineStep + 14;
        if (curY + boxH > y + h - 10) break;
        fillRectRgba(tex, x + 14, curY, w - 28, boxH, rowBg);
        strokeRectRgba(tex, x + 14, curY, w - 28, boxH, 1, {52, 76, 108, 175});
        drawWrappedTextRgba(tex, x + 24, curY + 9, lines[i], textScale, txtCol, maxTextW - 12, neededLines);
        curY += boxH + 10;
    }
}

void drawBootSplashScreen(RgbaTexture& tex, const VrMenuPanelState& menu) {
    fillRectRgba(tex, 36, 240, tex.width - 72, 752, {10, 14, 22, 246});
    strokeRectRgba(tex, 36, 240, tex.width - 72, 752, 4, {58, 124, 210, 255});

    if (menu.splashArtwork != nullptr && menu.splashArtwork->valid()) {
        const int imgH = 608;
        const int imgW = (imgH * menu.splashArtwork->width) / std::max(1, menu.splashArtwork->height);
        const int clampW = std::min(imgW, tex.width - 112);
        const int imgX = (tex.width - clampW) / 2;
        const int imgY = 256;
        blitRgbaScaled(tex, *menu.splashArtwork, imgX, imgY, clampW, imgH);
        strokeRectRgba(tex, imgX - 2, imgY - 2, clampW + 4, imgH + 4, 3, {92, 160, 245, 255});
    } else {
        fillRectRgba(tex, 240, 330, 520, 320, {188, 36, 36, 255});
        fillRectRgba(tex, 776, 330, 520, 320, {34, 96, 208, 255});
        drawTextRgba(tex, 356, 444, "GRAN TURISMO", 8, {250, 252, 255, 255});
        drawTextRgba(tex, 404, 544, "VR EDITION (1997 -> QUEST 3)", 4, {220, 232, 255, 255});
    }

    int infoY = 884;
    for (size_t i = 0; i < menu.infoLines.size() && i < 2; ++i) {
        const ColorRgba8 col = (i == 1) ? ColorRgba8{120, 225, 255, 255} : ColorRgba8{230, 238, 250, 255};
        drawTextRgba(tex, 72, infoY, menu.infoLines[i], 3, col, tex.width - 144);
        infoY += 42;
    }
}

void drawLoadingScreen(RgbaTexture& tex, const VrMenuPanelState& menu) {
    fillRectRgba(tex, 48, 264, tex.width - 96, 292, {16, 24, 38, 242});
    strokeRectRgba(tex, 48, 264, tex.width - 96, 292, 4, {68, 138, 230, 255});

    const float p = std::clamp(menu.loadingProgress, 0.0f, 1.0f);
    const int pct = static_cast<int>(std::lround(p * 100.0f));
    const std::string detail = menu.loadingDetail.empty()
                                   ? std::string("Preparing PS1 course & vehicle telemetry...")
                                   : menu.loadingDetail;
    drawTextRgba(tex, 84, 300, detail, 4, {245, 248, 255, 255}, tex.width - 280);
    drawTextRgba(tex, tex.width - 210, 300, std::to_string(pct) + "%", 4, {120, 228, 255, 255});

    const int barX = 84;
    const int barY = 384;
    const int barW = tex.width - 168;
    const int barH = 68;
    fillRectRgba(tex, barX, barY, barW, barH, {10, 14, 22, 255});
    strokeRectRgba(tex, barX, barY, barW, barH, 3, {80, 145, 235, 255});
    const int fillW = static_cast<int>(static_cast<float>(barW - 16) * p);
    if (fillW > 0) {
        const int split = std::min(fillW, (barW - 16) / 2);
        fillRectRgba(tex, barX + 8, barY + 8, split, barH - 16, {220, 48, 44, 255});
        if (fillW > split) {
            fillRectRgba(tex, barX + 8 + split, barY + 8, fillW - split, barH - 16, {48, 138, 245, 255});
        }
    }
    drawTextRgba(tex, 84, 480, "TIP: Keep eyes through the apex; brake straight before turn-in.", 2,
                 {220, 232, 250, 255}, tex.width - 168);

    const std::vector<std::string> fallbackLines = {
        "R2 Trigger: Gas   |   L2 Trigger: Brake (Hold at stop for Reverse)",
        "Left/Right Stick or Grip Wheel Rim: Steer   |   A / X: Shift Up   B / Y: Shift Down",
        "Stick Click: Recenter VR View   |   Hold X + Sticks: Adjust Driver Seat"
    };
    drawInfoCardRgba(tex, 48, 588, tex.width - 96, 396,
                     "QUICK CONTROLS REMINDER",
                     menu.infoLines.empty() ? fallbackLines : menu.infoLines,
                     false);
}

void drawControlsTutorialScreen(RgbaTexture& tex, const VrMenuPanelState& menu) {
    // Visual Quest 3 Touch Controllers schematic + big callout boxes (y = 248..864)
    fillRectRgba(tex, 40, 248, tex.width - 80, 612, {15, 21, 32, 242});
    strokeRectRgba(tex, 40, 248, tex.width - 80, 612, 3, {58, 118, 200, 255});

    // Left Touch Controller graphic
    const int lx = 480;
    const int ly = 420;
    drawCircleRgba(tex, lx, ly, 84, {72, 148, 235, 255});
    drawCircleRgba(tex, lx, ly, 72, {24, 34, 50, 255});
    fillRectRgba(tex, lx - 32, ly + 44, 64, 108, {36, 48, 68, 255});
    strokeRectRgba(tex, lx - 32, ly + 44, 64, 108, 3, {78, 152, 238, 255});
    drawCircleRgba(tex, lx, ly - 12, 24, {115, 215, 255, 255});
    drawCircleRgba(tex, lx - 44, ly + 16, 14, {225, 190, 70, 255});
    drawCircleRgba(tex, lx - 24, ly + 40, 14, {225, 190, 70, 255});
    drawTextRgba(tex, lx - 60, ly + 166, "LEFT TOUCH", 2, {175, 215, 255, 255});

    // Right Touch Controller graphic
    const int rx = 1056;
    const int ry = 420;
    drawCircleRgba(tex, rx, ry, 84, {225, 72, 68, 255});
    drawCircleRgba(tex, rx, ry, 72, {24, 34, 50, 255});
    fillRectRgba(tex, rx - 32, ry + 44, 64, 108, {36, 48, 68, 255});
    strokeRectRgba(tex, rx - 32, ry + 44, 64, 108, 3, {225, 82, 76, 255});
    drawCircleRgba(tex, rx, ry - 12, 24, {255, 165, 120, 255});
    drawCircleRgba(tex, rx + 44, ry + 16, 14, {120, 240, 160, 255});
    drawCircleRgba(tex, rx + 24, ry + 40, 14, {255, 130, 120, 255});
    drawTextRgba(tex, rx - 66, ry + 166, "RIGHT TOUCH", 2, {250, 192, 186, 255});

    auto drawCallout = [&](int bx, int by, int bw, int targetX, int targetY,
                           const std::string& head, const std::string& sub, const ColorRgba8& accent) {
        const int bh = 72;
        fillRectRgba(tex, bx, by, bw, bh, {20, 28, 42, 244});
        strokeRectRgba(tex, bx, by, bw, bh, 3, accent);
        drawTextRgba(tex, bx + 14, by + 12, head, 2, accent, bw - 28);
        drawTextRgba(tex, bx + 14, by + 40, sub, 2, {232, 240, 252, 255}, bw - 28);
        const int lineX = (targetX < bx) ? bx : (bx + bw);
        drawLineRgba(tex, static_cast<float>(lineX), static_cast<float>(by + bh / 2),
                     static_cast<float>(targetX), static_cast<float>(targetY), 3.0f, accent);
    };

    // Left callouts
    drawCallout(60, 272, 316, lx - 48, ly - 48, "L2 TRIGGER", "BRAKE / HOLD=REV", {110, 210, 255, 255});
    drawCallout(60, 364, 316, lx - 20, ly - 12, "L-STICK / GRIP", "STEER (6DoF WHEEL)", {110, 210, 255, 255});
    drawCallout(60, 456, 316, lx - 40, ly + 16, "X + STICKS", "ADJUST SEAT POS", {240, 200, 90, 255});
    drawCallout(60, 548, 316, lx - 24, ly + 40, "Y / MENU", "PAUSE / GUIDE / SET", {190, 210, 235, 255});

    // Right callouts
    drawCallout(1160, 272, 316, rx + 48, ry - 48, "R2 TRIGGER", "GAS / THROTTLE", {255, 120, 110, 255});
    drawCallout(1160, 364, 316, rx + 40, ry + 16, "A / B BUTTONS", "SHIFT UP / DOWN", {130, 240, 165, 255});
    drawCallout(1160, 456, 316, rx + 20, ry - 12, "STICK CLICK", "RECENTER VR VIEW", {120, 225, 255, 255});
    drawCallout(1160, 548, 316, rx, ry + 84, "GRIP TRIGGER", "GRAB 3D STEERING", {245, 195, 110, 255});

    // Driving & Cornering Pro-Tips Box
    fillRectRgba(tex, 60, 652, tex.width - 120, 184, {22, 32, 48, 242});
    strokeRectRgba(tex, 60, 652, tex.width - 120, 184, 2, {75, 145, 220, 255});
    drawTextRgba(tex, 84, 668, "GT1 BRAKING & CORNERING GUIDE:", 2, {252, 214, 102, 255});
    drawTextRgba(tex, 84, 704, "1. Brake BEFORE turns in a straight line; ease off L2 before apex.", 2,
                 {230, 240, 252, 255}, tex.width - 168);
    drawTextRgba(tex, 84, 740, "2. Steer smoothly through corners; look far ahead toward the exit.", 2,
                 {230, 240, 252, 255}, tex.width - 168);
    drawTextRgba(tex, 84, 776, "3. Y / Menu opens Settings & Guide anytime; hold L2 at stop = Reverse.", 2,
                 {185, 228, 255, 255}, tex.width - 168);

    // Back button aligned inside bottom of button area
    drawMenuButtonColumn(tex, menu, 40, tex.width - 80, 880, 988);
}

}  // namespace

Pose VrRenderer::computeComfortCameraAnchor(const Pose& carBodyPose,
                                            const Vec3& driverEyeLocal,
                                            const ComfortSettings& comfort,
                                            const SeatCalibration& seat) {
    // Apply seat height/fore-aft calibration in car-local space only.
    // OpenXR recenterOrigin/yawOffsetRad is applied by core/vr to head/hand poses.
    const Vec3 eyeLocal = driverEyeLocal + seat.seatOffsetMeters;
    const Vec3 worldPos = carBodyPose.transformPoint(eyeLocal);

    Quat anchorOrient = carBodyPose.orientation.normalized();
    if (comfort.horizonLockEnabled) {
        const float strength = std::clamp(comfort.horizonLockStrength, 0.0f, 1.0f);
        if (strength > 1e-4f) {
            const Vec3 carFwd = anchorOrient.rotate({0.0f, 0.0f, -1.0f});
            const Vec3 flatFwd{carFwd.x, 0.0f, carFwd.z};
            if (flatFwd.lengthSq() > 1e-6f) {
                const Vec3 fwdNorm = flatFwd.normalized();
                const float yaw = std::atan2(-fwdNorm.x, -fwdNorm.z);
                const Quat yawOnly = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, yaw);
                anchorOrient = Quat::slerp(anchorOrient, yawOnly, strength);
            }
        }
    }

    return Pose{anchorOrient.normalized(), worldPos};
}

float VrRenderer::computeComfortVignette(float speedMps,
                                         float impactImpulse,
                                         const ComfortSettings& comfort) {
    if (!comfort.vignetteEnabled) {
        return 0.0f;
    }
    const float absSpeed = std::isfinite(speedMps) ? std::abs(speedMps) : 0.0f;
    const float safeImpulse = (std::isfinite(impactImpulse) && impactImpulse > 0.0f) ? impactImpulse : 0.0f;

    const float speedT = std::clamp((absSpeed - 15.0f) / 55.0f, 0.0f, 1.0f);
    const float speedVignette = speedT * 0.55f;

    const float impactT = std::clamp(safeImpulse / 10.0f, 0.0f, 1.0f);
    const float impactVignette = impactT * 0.90f;

    const float combined = std::clamp(
        std::max(speedVignette, impactVignette) + 0.15f * std::min(speedVignette, impactVignette),
        0.0f, 1.0f);
    const float maxIntensity = std::clamp(comfort.vignetteMaxIntensity, 0.0f, 1.0f);
    return std::clamp(combined * maxIntensity, 0.0f, 1.0f);
}

bool VrRenderer::intersectRayCurvedPanel(const Vec3& rayOrigin,
                                         const Vec3& rayDir,
                                         const Pose& panelPose,
                                         float panelRadiusM,
                                         float panelWidthM,
                                         float panelHeightM,
                                         Vec2& outUv) {
    if (panelWidthM <= 1e-4f || panelHeightM <= 1e-4f) {
        return false;
    }
    const float dirLenSq = rayDir.lengthSq();
    if (dirLenSq <= 1e-8f) {
        return false;
    }

    const Pose invPanel = panelPose.inverse();
    const Vec3 o = invPanel.transformPoint(rayOrigin);
    const Vec3 d = invPanel.transformDirection(rayDir).normalized();

    // Flat fallback if radius is invalid or practically infinite.
    if (panelRadiusM <= 0.05f || panelRadiusM > 1000.0f) {
        if (std::abs(d.z) < 1e-5f) {
            return false;
        }
        const float t = -o.z / d.z;
        if (t <= 0.0f) {
            return false;
        }
        const Vec3 hit = o + d * t;
        const float u = 0.5f + hit.x / panelWidthM;
        const float v = 0.5f + hit.y / panelHeightM;
        if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
            return false;
        }
        outUv = {u, v};
        return true;
    }

    // Cylinder centered at (0, 0, 0) in panel-local space; panel arc on -Z hemisphere at radius R.
    const float R = panelRadiusM;
    const float halfAngle = std::min(kPi * 0.49f, (panelWidthM * 0.5f) / R);
    const float a = d.x * d.x + d.z * d.z;
    if (a <= 1e-8f) {
        return false;
    }
    const float b = 2.0f * (o.x * d.x + o.z * d.z);
    const float c = o.x * o.x + o.z * o.z - R * R;
    const float disc = b * b - 4.0f * a * c;
    if (disc < 0.0f) {
        return false;
    }

    const float sqrtDisc = std::sqrt(disc);
    const float inv2a = 0.5f / a;
    const float tCandidates[2] = {(-b - sqrtDisc) * inv2a, (-b + sqrtDisc) * inv2a};

    float bestT = 1e30f;
    Vec2 bestUv{};
    bool found = false;

    for (float t : tCandidates) {
        if (t <= 1e-4f || t >= bestT) {
            continue;
        }
        const Vec3 hit = o + d * t;
        // Must lie on the front concave arc (-Z hemisphere)
        if (hit.z >= 0.0f) {
            continue;
        }
        const float theta = std::atan2(hit.x, -hit.z);
        if (std::abs(theta) > halfAngle) {
            continue;
        }
        const float v = 0.5f + hit.y / panelHeightM;
        if (v < 0.0f || v > 1.0f) {
            continue;
        }
        const float u = 0.5f + theta / (2.0f * halfAngle);
        bestT = t;
        bestUv = {std::clamp(u, 0.0f, 1.0f), std::clamp(v, 0.0f, 1.0f)};
        found = true;
    }

    if (found) {
        outUv = bestUv;
    }
    return found;
}

namespace render_internal {

SubMesh buildCurvedPanelMesh(float radiusM,
                             float widthM,
                             float heightM,
                             int cols,
                             int rows) {
    SubMesh mesh{};
    cols = std::max(2, cols);
    rows = std::max(1, rows);

    const bool curved = (radiusM > 0.05f && radiusM <= 1000.0f);
    const float halfAngle = curved ? std::min(kPi * 0.49f, (widthM * 0.5f) / radiusM) : 0.0f;

    for (int r = 0; r <= rows; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(rows);
        const float y = (v - 0.5f) * heightM;
        for (int c = 0; c <= cols; ++c) {
            const float u = static_cast<float>(c) / static_cast<float>(cols);
            Vec3 pos{};
            Vec3 normal{0.0f, 0.0f, 1.0f};
            if (curved) {
                const float theta = (u - 0.5f) * 2.0f * halfAngle;
                pos = {radiusM * std::sin(theta), y, -radiusM * std::cos(theta)};
                normal = Vec3{-std::sin(theta), 0.0f, std::cos(theta)}.normalized();
            } else {
                pos = {(u - 0.5f) * widthM, y, 0.0f};
            }
            mesh.vertices.push_back(Vertex{pos, normal, {u, v}, {255, 255, 255, 255}, 0.0f});
        }
    }

    const int stride = cols + 1;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const uint32_t i00 = static_cast<uint32_t>(r * stride + c);
            const uint32_t i10 = i00 + 1;
            const uint32_t i01 = static_cast<uint32_t>((r + 1) * stride + c);
            const uint32_t i11 = i01 + 1;
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i10);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i01);
        }
    }
    return mesh;
}

RgbaTexture buildCockpitMaterialAtlasTexture() {
    RgbaTexture tex{};
    tex.width = 2048;
    tex.height = 2048;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 255);

    const int W = tex.width;
    const int H = tex.height;
    auto setPx = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        if (x < 0 || y < 0 || x >= W || y >= H) return;
        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 4;
        tex.rgba[idx + 0] = r;
        tex.rgba[idx + 1] = g;
        tex.rgba[idx + 2] = b;
        tex.rgba[idx + 3] = a;
    };

    // Remember: flipRgbaVertical(tex) runs at the end, so top-down pixel y maps to v = 1.0 - y / H.
    // Tile A: u 0.00..0.50, v 0.00..0.50 -> x 0..1024, y 1024..2048 (High-Res 2x2 Twill Carbon Fiber)
    for (int y = 1024; y < 2048; ++y) {
        for (int x = 0; x < 1024; ++x) {
            const int cellX = x / 6;
            const int cellY = y / 6;
            const int phase = (cellX + cellY) & 3;
            const bool warp = (phase < 2);
            const float uCell = static_cast<float>(x % 6) / 6.0f;
            const float vCell = static_cast<float>(y % 6) / 6.0f;
            const float fiber = warp ? std::sin(uCell * kPi) : std::sin(vCell * kPi);
            const float crossFade = warp ? (0.85f + 0.15f * std::sin(vCell * kPi))
                                         : (0.85f + 0.15f * std::sin(uCell * kPi));
            const float shade = warp ? (24.0f + 34.0f * fiber * crossFade)
                                     : (16.0f + 22.0f * fiber * crossFade);
            const uint8_t c = static_cast<uint8_t>(std::clamp(shade, 12.0f, 68.0f));
            setPx(x, y, c, static_cast<uint8_t>(c + 2), static_cast<uint8_t>(c + 6));
        }
    }

    // Tile B: u 0.50..1.00, v 0.00..0.50 -> x 1024..2048, y 1024..2048
    // Smooth Satin Fine-Grain Dash Leather (NO chunky dots!) + delicate double-stitch only in v: 0.015..0.042
    for (int y = 1024; y < 2048; ++y) {
        const float v = 1.0f - static_cast<float>(y) / static_cast<float>(H);
        const bool stitchLine = (std::abs(v - 0.022f) < 0.0014f) || (std::abs(v - 0.035f) < 0.0014f);
        for (int x = 1024; x < 2048; ++x) {
            const uint32_t ux = static_cast<uint32_t>(x);
            const uint32_t uy = static_cast<uint32_t>(y);
            const uint32_t h1 = (ux * 73856093u) ^ (uy * 19349663u);
            const uint32_t h2 = ((ux >> 1) * 83492791u) ^ ((uy >> 1) * 2971215073u);
            const int finePebble = static_cast<int>((h1 & 3u) + ((h2 >> 4) & 3u));
            const float subtleWave = std::sin(static_cast<float>(x) * 0.03f) * std::cos(static_cast<float>(y) * 0.03f) * 1.5f;
            const uint8_t base = static_cast<uint8_t>(std::clamp(32.0f + static_cast<float>(finePebble) * 0.8f + subtleWave, 26.0f, 44.0f));
            if (stitchLine && ((x % 14) < 8)) {
                setPx(x, y, 215, 40, 36);
            } else {
                setPx(x, y, base, static_cast<uint8_t>(base + 1), static_cast<uint8_t>(base + 4));
            }
        }
    }

    // Tile C: u 0.00..0.50, v 0.50..0.75 -> x 0..1024, y 512..1024 (Bright Machined Brushed Billet Aluminum)
    for (int y = 512; y < 1024; ++y) {
        const uint32_t rowNoise = (static_cast<uint32_t>(y * 2654435761u) >> 24) & 15u;
        const float sheenBand = std::sin(static_cast<float>(y - 512) / 512.0f * kPi) * 12.0f;
        for (int x = 0; x < 1024; ++x) {
            const float streak = std::sin(static_cast<float>(x) * 0.035f + static_cast<float>(y) * 0.18f) * 6.0f;
            const uint32_t grain = ((static_cast<uint32_t>(x * 1664525u + y * 1013904223u)) >> 28) & 7u;
            const float val = 158.0f + sheenBand + static_cast<float>(rowNoise) * 0.65f + streak + static_cast<float>(grain) * 0.7f;
            const uint8_t r = static_cast<uint8_t>(std::clamp(val - 3.0f, 128.0f, 226.0f));
            const uint8_t g = static_cast<uint8_t>(std::clamp(val + 1.0f, 132.0f, 230.0f));
            const uint8_t b = static_cast<uint8_t>(std::clamp(val + 8.0f, 138.0f, 238.0f));
            setPx(x, y, r, g, b);
        }
    }

    // Tile D: u 0.50..1.00, v 0.50..0.75 -> x 1024..2048, y 512..1024
    // Rich Dark Alcantara/Carpet (x < 1536) + Crisp Speaker Mesh Grille (x >= 1536)
    for (int y = 512; y < 1024; ++y) {
        for (int x = 1024; x < 2048; ++x) {
            if (x < 1536) {
                const uint32_t fuzz = (((static_cast<uint32_t>(x) * 83492791u) ^ (static_cast<uint32_t>(y) * 2971215073u)) >> 27) & 7u;
                const float rib = std::sin(static_cast<float>(x) * 0.18f) * 2.5f;
                const uint8_t c = static_cast<uint8_t>(std::clamp(25.0f + rib + static_cast<float>(fuzz) * 0.8f, 18.0f, 38.0f));
                setPx(x, y, c, static_cast<uint8_t>(c + 1), static_cast<uint8_t>(c + 3));
            } else {
                const int gx = (x % 8) - 4;
                const int gy = ((y + ((x / 8) & 1) * 4) % 8) - 4;
                const bool hole = (gx * gx + gy * gy) <= 4;
                const uint8_t c = hole ? 10 : 54;
                setPx(x, y, c, static_cast<uint8_t>(c + 2), static_cast<uint8_t>(c + 6));
            }
        }
    }

    // Tile E: u 0.00..0.50, v 0.75..1.00 -> x 0..1024, y 0..512 (Razor-Sharp Illuminated 90s JDM Center Stack)
    fillRectRgba(tex, 0, 0, 1024, 512, {16, 18, 24, 255});
    strokeRectRgba(tex, 12, 12, 1000, 488, 4, {72, 82, 98, 255});

    // Top section (y 22..198): Triple gauges (TURBO BAR / OIL TEMP / OIL PRESS)
    fillRectRgba(tex, 28, 24, 968, 174, {10, 12, 16, 255});
    strokeRectRgba(tex, 28, 24, 968, 174, 3, {96, 106, 124, 255});
    const char* auxTitles[3] = {"TURBO BAR", "OIL TEMP", "OIL PRESS"};
    const float needleAngles[3] = {0.42f, -0.15f, 0.28f};
    for (int g = 0; g < 3; ++g) {
        const int gcx = 192 + g * 320;
        const int gcy = 110;
        drawCircleRgba(tex, gcx, gcy, 74, {18, 20, 26, 255}, 5, {188, 198, 212, 255});
        drawCircleRgba(tex, gcx, gcy, 66, {14, 16, 22, 255}, 2, {54, 62, 76, 255});
        for (int t = 0; t <= 12; ++t) {
            const float ang = -2.15f + (static_cast<float>(t) / 12.0f) * 4.30f;
            const float dx = std::sin(ang);
            const float dy = -std::cos(ang);
            const ColorRgba8 tc = (t >= 9) ? ColorRgba8{255, 68, 45, 255} : ColorRgba8{245, 248, 255, 255};
            const float rIn = (t % 3 == 0) ? 44.0f : 52.0f;
            drawLineRgba(tex, gcx + dx * rIn, gcy + dy * rIn, gcx + dx * 61.0f, gcy + dy * 61.0f,
                         (t % 3 == 0) ? 3.5f : 2.0f, tc);
        }
        drawTextRgba(tex, gcx - static_cast<int>(std::strlen(auxTitles[g]) * 6) / 2, gcy + 22, auxTitles[g], 1, {255, 196, 95, 255});
        drawLineRgba(tex, static_cast<float>(gcx), static_cast<float>(gcy),
                     gcx + std::sin(needleAngles[g]) * 52.0f, gcy - std::cos(needleAngles[g]) * 52.0f,
                     4.0f, {255, 58, 32, 255});
        drawCircleRgba(tex, gcx, gcy, 8, {45, 48, 56, 255}, 2, {210, 218, 230, 255});
    }

    // Middle section (y 212..354): Crisp GT-1 EQ / Radio Spectrum Display + Climate Readout
    fillRectRgba(tex, 28, 212, 968, 140, {12, 20, 24, 255});
    strokeRectRgba(tex, 28, 212, 968, 140, 3, {78, 96, 116, 255});
    fillRectRgba(tex, 46, 226, 636, 112, {12, 34, 30, 255});
    strokeRectRgba(tex, 46, 226, 636, 112, 3, {62, 220, 175, 255});
    drawTextRgba(tex, 66, 242, "GT-1 STUDIO   97.5 FM", 3, {125, 255, 208, 255});
    drawTextRgba(tex, 66, 276, "A/C AUTO  20.5 C  STEREO", 2, {255, 202, 92, 255});
    // Glowing EQ spectrum bars
    const std::array<int, 14> eqHeights{18, 30, 42, 36, 48, 44, 28, 38, 46, 34, 24, 40, 32, 20};
    for (size_t b = 0; b < eqHeights.size(); ++b) {
        const int bx = 420 + static_cast<int>(b) * 18;
        const int bh = eqHeights[b];
        fillRectRgba(tex, bx, 324 - bh, 12, bh, (bh > 40) ? ColorRgba8{255, 165, 55, 255} : ColorRgba8{75, 245, 185, 255});
    }
    // Climate / Audio rotary dial surrounds on right
    drawCircleRgba(tex, 766, 282, 42, {34, 38, 46, 255}, 4, {188, 198, 214, 255});
    drawCircleRgba(tex, 902, 282, 42, {34, 38, 46, 255}, 4, {188, 198, 214, 255});
    drawTextRgba(tex, 748, 314, "VOL", 1, {160, 210, 245, 255});
    drawTextRgba(tex, 882, 314, "TEMP", 1, {255, 190, 100, 255});

    // Bottom section (y 368..490): Glowing buttons + Red ENGINE START + Toggle Switch Plates
    fillRectRgba(tex, 28, 368, 968, 120, {18, 20, 26, 255});
    const char* btnLbls[4] = {"MODE", "A/C", "DEF", "HAZ"};
    for (int b = 0; b < 4; ++b) {
        const int bx = 44 + b * 144;
        fillRectRgba(tex, bx, 386, 124, 82, {26, 32, 42, 255});
        strokeRectRgba(tex, bx, 386, 124, 82, 3, (b == 3) ? ColorRgba8{255, 72, 55, 255} : ColorRgba8{255, 175, 65, 255});
        fillRectRgba(tex, bx + 22, 402, 80, 10, (b == 1) ? ColorRgba8{70, 230, 255, 255} : ColorRgba8{255, 195, 80, 255});
        drawTextRgba(tex, bx + 32, 430, btnLbls[b], 2, {235, 242, 252, 255});
    }
    // Red ENGINE START button
    drawCircleRgba(tex, 712, 427, 46, {212, 26, 22, 255}, 5, {212, 220, 232, 255});
    drawTextRgba(tex, 678, 410, "ENGINE", 2, {255, 245, 240, 255});
    drawTextRgba(tex, 684, 432, "START", 2, {255, 245, 240, 255});
    // Dual toggle switch plates with red safety covers
    for (int sw = 0; sw < 2; ++sw) {
        const int sx = 804 + sw * 90;
        fillRectRgba(tex, sx, 384, 72, 86, {34, 38, 46, 255});
        strokeRectRgba(tex, sx, 384, 72, 86, 2, {155, 165, 180, 255});
        fillRectRgba(tex, sx + 12, 392, 48, 34, {210, 32, 28, 255});
        fillRectRgba(tex, sx + 26, 434, 20, 26, {195, 205, 218, 255});
    }

    // Tile F: u 0.50..1.00, v 0.75..1.00 -> x 1024..2048, y 0..512
    // Racing Bucket Seat Suede (1024..1600) + Crimson Bolster/Piping/Harness (1600..2048)
    for (int y = 0; y < 512; ++y) {
        for (int x = 1024; x < 2048; ++x) {
            const uint32_t grain = ((static_cast<uint32_t>(x * 48271u ^ y * 16807u)) >> 26) & 7u;
            if (x < 1600) {
                const int stitch = ((y % 96) < 2) ? 8 : 0;
                const uint8_t c = static_cast<uint8_t>(std::clamp(28 + static_cast<int>(grain) + stitch, 20, 50));
                setPx(x, y, c, c, static_cast<uint8_t>(c + 4));
            } else if (x < 1880) {
                const uint8_t r = static_cast<uint8_t>(std::clamp(172 + static_cast<int>(grain) * 2, 155, 212));
                const uint8_t g = static_cast<uint8_t>(std::clamp(26 + static_cast<int>(grain) / 2, 20, 40));
                const uint8_t b = static_cast<uint8_t>(std::clamp(28 + static_cast<int>(grain) / 2, 22, 42));
                setPx(x, y, r, g, b);
            } else {
                // Woven racing harness nylon strap weave
                const float weave = 0.85f + 0.15f * std::sin(static_cast<float>(y) * 0.75f);
                const bool edgeStripe = (x < 1900 || x > 2028);
                if (edgeStripe) {
                    setPx(x, y, 36, 38, 42);
                } else {
                    setPx(x, y,
                          static_cast<uint8_t>(std::clamp(198.0f * weave, 140.0f, 225.0f)),
                          26, 24);
                }
            }
        }
    }

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildGaugeClusterFaceTexture(float redlineRpm, float maxRpm, bool useMph) {
    RgbaTexture tex{};
    tex.width = 1024;
    tex.height = 512;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 0);

    fillRectRgba(tex, 0, 0, tex.width, tex.height, {10, 12, 18, 255});
    strokeRectRgba(tex, 4, 4, tex.width - 8, tex.height - 8, 4, {52, 62, 80, 255});

    auto drawDial = [&](int cx, int cy, int rad, int numTicks, int redStartTick, const char* unitLabel, int stepVal) {
        drawCircleRgba(tex, cx, cy, rad, {14, 18, 26, 255}, 6, {125, 140, 162, 255});
        drawCircleRgba(tex, cx, cy, rad - 8, {16, 20, 28, 255}, 2, {48, 60, 78, 255});

        // Glowing arc accent inside outer rim
        for (int s = 0; s < 160; ++s) {
            const float t = static_cast<float>(s) / 160.0f;
            const float ang = -2.2f + t * 4.4f;
            const float dx = std::sin(ang);
            const float dy = -std::cos(ang);
            const bool isRed = (redStartTick >= 0 && t >= (static_cast<float>(redStartTick) / static_cast<float>(numTicks)));
            const ColorRgba8 arcCol = isRed ? ColorRgba8{245, 50, 42, 255} : ColorRgba8{55, 145, 225, 210};
            fillRectRgba(tex,
                         static_cast<int>(std::lround(cx + dx * (rad - 14))) - 1,
                         static_cast<int>(std::lround(cy + dy * (rad - 14))) - 1,
                         3, 3, arcCol);
        }

        for (int i = 0; i <= numTicks; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(numTicks);
            // Matches computeTachNeedleAngleRad/computeSpeedNeedleAngleRad: -2.2..+2.2 rad, 0 = 12 o'clock
            const float ang = -2.2f + t * 4.4f;
            const float dx = std::sin(ang);
            const float dy = -std::cos(ang);  // 12 o'clock is -Y in image space
            const bool isRed = (redStartTick >= 0 && i >= redStartTick);
            const ColorRgba8 tickCol = isRed ? ColorRgba8{255, 68, 52, 255} : ColorRgba8{235, 242, 252, 255};
            const float rOuter = static_cast<float>(rad - 18);
            const float rInner = static_cast<float>(rad - ((i % 2 == 0) ? 42 : 30));
            drawLineRgba(tex, cx + dx * rInner, cy + dy * rInner, cx + dx * rOuter, cy + dy * rOuter,
                         (i % 2 == 0) ? 4.0f : 2.2f, tickCol);

            if (i % 2 == 0) {
                char numBuf[8];
                std::snprintf(numBuf, sizeof(numBuf), "%d", i * stepVal);
                const int lx = static_cast<int>(std::lround(cx + dx * (rad - 66))) - 12;
                const int ly = static_cast<int>(std::lround(cy + dy * (rad - 66))) - 8;
                drawTextRgba(tex, lx, ly, numBuf, 2, tickCol);
            }
        }
        drawTextRgba(tex, cx - 32, cy + 56, unitLabel, 2, {165, 200, 240, 255});
    };

    const float safeMaxRpm = std::max(maxRpm, 4000.0f);
    const int rpmSteps = std::clamp(static_cast<int>(std::lround(safeMaxRpm / 1000.0f)), 5, 12);
    const int redStart = std::clamp(static_cast<int>(std::floor((redlineRpm / safeMaxRpm) * (rpmSteps * 2))), 1, rpmSteps * 2);
    // rad=168 at x=200 (right edge 368) and x=824 (left edge 656) leaves crisp clearance around LCD x=392..632
    drawDial(200, 256, 168, rpmSteps * 2, redStart, "x1000", 1);

    drawDial(824, 256, 168, 14, -1, useMph ? "MPH" : "KM/H", 20);

    // Center digital bay frame (x=392..632, width 240, zero dial overlap)
    fillRectRgba(tex, 392, 92, 240, 328, {8, 12, 18, 255});
    strokeRectRgba(tex, 392, 92, 240, 328, 3, {52, 92, 134, 255});

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildDigitalClusterTexture(const CockpitTelemetry& telemetry) {
    RgbaTexture tex{};
    tex.width = 256;
    tex.height = 128;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 0);

    fillRectRgba(tex, 0, 0, tex.width, tex.height, {8, 14, 22, 235});
    strokeRectRgba(tex, 2, 2, tex.width - 4, tex.height - 4, 2, {46, 140, 210, 255});

    // Gear box on left
    fillRectRgba(tex, 10, 10, 68, 72, {14, 26, 40, 255});
    strokeRectRgba(tex, 10, 10, 68, 72, 2, {65, 180, 245, 255});
    char gearBuf[8];
    if (telemetry.gear <= 0) {
        std::snprintf(gearBuf, sizeof(gearBuf), "R");
    } else {
        std::snprintf(gearBuf, sizeof(gearBuf), "%d", std::clamp(static_cast<int>(telemetry.gear), 1, 9));
    }
    const ColorRgba8 gearCol = (telemetry.rpm >= telemetry.redlineRpm * 0.96f)
                                   ? ColorRgba8{255, 70, 50, 255}
                                   : ColorRgba8{255, 200, 60, 255};
    drawTextRgba(tex, 28, 22, gearBuf, 6, gearCol);

    // Digital speed on right
    const float spd = telemetry.useMph ? telemetry.speedMph : telemetry.speedKmh;
    char spdBuf[16];
    std::snprintf(spdBuf, sizeof(spdBuf), "%3d", std::max(0, static_cast<int>(std::lround(spd))));
    drawTextRgba(tex, 96, 16, spdBuf, 4, {235, 245, 255, 255});
    drawTextRgba(tex, 202, 32, telemetry.useMph ? "MPH" : "KMH", 2, {120, 190, 245, 255});

    // Lap & Position
    char lapBuf[64];
    if (telemetry.totalLaps > 0) {
        std::snprintf(lapBuf, sizeof(lapBuf), "LAP %d/%d  P%d/%d",
                      std::max(1, telemetry.currentLap), telemetry.totalLaps,
                      std::max(1, telemetry.rank), std::max(1, telemetry.totalCars));
    } else {
        std::snprintf(lapBuf, sizeof(lapBuf), "LAP %d  TIME TRIAL", std::max(1, telemetry.currentLap));
    }
    drawTextRgba(tex, 92, 58, lapBuf, 2, {180, 225, 255, 255});

    // Lap / Best split timer at bottom
    const std::string curT = "TIME " + formatLapTimer(telemetry.lapTimeSec);
    const std::string bestT = "BEST " + formatLapTimer(telemetry.bestLapTimeSec);
    drawTextRgba(tex, 12, 88, curT, 2, {110, 245, 185, 255});
    drawTextRgba(tex, 12, 108, bestT, 2, {210, 215, 230, 255});

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildMenuPanelTexture(const VrMenuPanelState& menu) {
    const bool allowBackdrop =
        (menu.backdropArtwork != nullptr && menu.backdropArtwork->valid() &&
         menu.kind != MenuPanelKind::Title && menu.kind != MenuPanelKind::Standard);
    const RgbaTexture* keyPtr = allowBackdrop ? menu.backdropArtwork : nullptr;
    const int keyW = keyPtr ? keyPtr->width : 0;
    const int keyH = keyPtr ? keyPtr->height : 0;
    const uint32_t keySample = (keyPtr && keyPtr->rgba.size() >= 8)
                                   ? (static_cast<uint32_t>(keyPtr->rgba[0]) |
                                      (static_cast<uint32_t>(keyPtr->rgba[1]) << 8) |
                                      (static_cast<uint32_t>(keyPtr->rgba[keyPtr->rgba.size() - 2]) << 16) |
                                      (static_cast<uint32_t>(keyPtr->rgba[keyPtr->rgba.size() - 1]) << 24))
                                   : 0u;

    struct BackdropCache {
        std::mutex mtx;
        bool initialized = false;
        bool allowBackdrop = false;
        const RgbaTexture* backdropPtr = nullptr;
        int backdropW = 0;
        int backdropH = 0;
        uint32_t backdropSample = 0;
        RgbaTexture baseTex;
    };
    static BackdropCache cache;

    RgbaTexture tex{};
    {
        std::lock_guard<std::mutex> lock(cache.mtx);
        const bool hit = cache.initialized &&
                         cache.allowBackdrop == allowBackdrop &&
                         cache.backdropPtr == keyPtr &&
                         cache.backdropW == keyW &&
                         cache.backdropH == keyH &&
                         cache.backdropSample == keySample;
        if (!hit) {
            RgbaTexture base{};
            base.width = 1536;
            base.height = 1024;
            base.rgba.assign(static_cast<size_t>(base.width) * base.height * 4, 0);

            // Clean carbon-navy studio backdrop (suppress wheel/grid photo on Title/MainMenu so GT logo is clean & wheel-free)
            fillRectRgba(base, 0, 0, base.width, base.height, {8, 12, 20, 242});
            if (allowBackdrop) {
                blitRgbaBilinear(base, *keyPtr, 8, 8, base.width - 16, base.height - 16, 1.0f);
                for (int y = 8; y < base.height - 8; ++y) {
                    const float t = static_cast<float>(y) / static_cast<float>(base.height);
                    const uint8_t scrimA = static_cast<uint8_t>(std::clamp((0.66f + t * 0.30f) * 255.0f, 110.0f, 234.0f));
                    fillRectRgba(base, 8, y, base.width - 16, 1, {8, 10, 16, scrimA});
                }
            } else {
                for (int y = 8; y < base.height - 8; ++y) {
                    const float t = static_cast<float>(y) / static_cast<float>(base.height);
                    const uint8_t cr = static_cast<uint8_t>(10.0f + 12.0f * (1.0f - t));
                    const uint8_t cg = static_cast<uint8_t>(14.0f + 16.0f * (1.0f - t));
                    const uint8_t cb = static_cast<uint8_t>(24.0f + 26.0f * (1.0f - t));
                    fillRectRgba(base, 8, y, base.width - 16, 1, {cr, cg, cb, 242});
                }
            }

            // Metallic chrome outer bevel frame
            strokeRectRgba(base, 2, 2, base.width - 4, base.height - 4, 4, {172, 184, 202, 244});
            strokeRectRgba(base, 6, 6, base.width - 12, base.height - 12, 2, {56, 66, 82, 242});

            cache.initialized = true;
            cache.allowBackdrop = allowBackdrop;
            cache.backdropPtr = keyPtr;
            cache.backdropW = keyW;
            cache.backdropH = keyH;
            cache.backdropSample = keySample;
            cache.baseTex = std::move(base);
        }
        tex = cache.baseTex;
    }

    // Optional top Window Drag Bar (inside vTopDown in [0.00, 0.09] = y 0..92)
    const int hdrTop = menu.showWindowChrome ? 44 : 12;
    if (menu.showWindowChrome) {
        const ColorRgba8 barBg = menu.titleBarDragging
                                     ? ColorRgba8{36, 98, 178, 248}
                                     : (menu.titleBarHovered ? ColorRgba8{26, 66, 122, 244} : ColorRgba8{16, 22, 34, 244});
        const ColorRgba8 gripCol = (menu.titleBarHovered || menu.titleBarDragging)
                                       ? ColorRgba8{120, 230, 255, 255}
                                       : ColorRgba8{138, 162, 198, 224};
        fillRectRgba(tex, 8, 8, tex.width - 16, 34, barBg);
        fillRectRgba(tex, 8, 40, tex.width - 16, 2, gripCol);
        for (int g = 0; g < 3; ++g) {
            fillRectRgba(tex, tex.width / 2 - 48, 15 + g * 8, 96, 4, gripCol);
        }
        if (menu.titleBarHovered || menu.titleBarDragging) {
            drawTextRgba(tex, 28, 17, menu.titleBarDragging ? "MOVING WINDOW" : "DRAG TO MOVE", 2, gripCol);
        }
    }

    // Brushed graphite header bar with authentic GT1 slanted Blue/Red accent
    fillRectRgba(tex, 12, hdrTop, tex.width - 24, 136 - hdrTop, {14, 18, 28, 236});
    const int accentSpan = menu.showMiniMusicPlayer ? 860 : (tex.width - 24);
    fillRectRgba(tex, 12, 130, accentSpan / 2, 6, {225, 40, 38, 255});
    fillRectRgba(tex, 12 + accentSpan / 2, 130, accentSpan - accentSpan / 2, 6, {36, 122, 235, 255});

    // Clean GT emblem (NO wheels behind it!) + crisp large header text
    auto drawCleanGtEmblem = [&](int ex, int ey, int ew, int eh) {
        fillRectRgba(tex, ex, ey, ew, eh, {12, 16, 24, 248});
        strokeRectRgba(tex, ex, ey, ew, eh, 2, {158, 176, 204, 235});
        const int halfW = (ew - 20) / 2;
        drawSlantedParallelogram(tex, ex + 8, ey + 8, halfW, eh - 36, 10, {34, 118, 232, 255});
        drawSlantedParallelogram(tex, ex + 12 + halfW, ey + 8, halfW, eh - 36, 10, {222, 40, 38, 255});
        drawTextRgba(tex, ex + 26, ey + 14, "G", 4, {250, 252, 255, 255});
        drawTextRgba(tex, ex + 30 + halfW, ey + 14, "T", 4, {250, 252, 255, 255});
        drawTextRgba(tex, ex + 18, ey + eh - 22, "GRAN TURISMO", 2, {218, 232, 250, 255}, ew - 28);
    };

    const int titleTextY = menu.showWindowChrome ? 50 : 28;
    const int subTextY = menu.showWindowChrome ? 94 : 78;
    const bool hasCleanLogo = (menu.titleLogoArtwork != nullptr && menu.titleLogoArtwork->valid());
    const int subRightEdge = menu.showMiniMusicPlayer ? 872 : (tex.width - 40);
    if (menu.kind == MenuPanelKind::Title) {
        drawCleanGtEmblem(28, hdrTop + 4, 268, 130 - hdrTop - 8);
        drawTextRgba(tex, 320, titleTextY, menu.title, 4, {248, 250, 255, 255}, tex.width - 560);
        drawTextRgba(tex, 320, subTextY, menu.subtitle, 2, {195, 218, 242, 255}, std::max(160, subRightEdge - 320));
        drawSlantedParallelogram(tex, tex.width - 212, hdrTop + 8, 72, 28, 12, {36, 122, 235, 255});
        drawSlantedParallelogram(tex, tex.width - 128, hdrTop + 8, 72, 28, 12, {225, 40, 38, 255});
    } else if (hasCleanLogo && !menu.showMiniMusicPlayer) {
        blitRgbaBilinear(tex, *menu.titleLogoArtwork, tex.width - 296, hdrTop + 4, 260, 124 - hdrTop, 1.0f);
        drawTextRgba(tex, 40, titleTextY, menu.title, 4, {248, 250, 255, 255}, tex.width - 360);
        drawTextRgba(tex, 40, subTextY, menu.subtitle, 2, {190, 214, 242, 255}, tex.width - 360);
    } else {
        drawSlantedParallelogram(tex, tex.width - 216, hdrTop + 8, 68, 28, 12, {36, 122, 235, 255});
        drawSlantedParallelogram(tex, tex.width - 136, hdrTop + 8, 68, 28, 12, {225, 40, 38, 255});
        drawTextRgba(tex, 40, titleTextY, menu.title, 4, {248, 250, 255, 255}, tex.width - 280);
        drawTextRgba(tex, 40, subTextY, menu.subtitle, 2, {190, 214, 242, 255}, std::max(240, subRightEdge - 40));
    }

    // Status banner (narrowed on the left when compact Mini Music Player widget is docked top-right)
    const int bannerW = menu.showMiniMusicPlayer ? 836 : (tex.width - 72);
    fillRectRgba(tex, 36, 148, bannerW, 80, {12, 16, 26, 224});
    strokeRectRgba(tex, 36, 148, bannerW, 80, 2, {96, 114, 142, 224});
    drawWrappedTextRgba(tex, 54, 162, menu.statusBanner, 2, {248, 224, 142, 255}, std::max(160, bannerW - 36), 2);

    // Top-right persistent compact Mini Music Player widget (exact UV hit-test bounds from renderer.h)
    if (menu.showMiniMusicPlayer) {
        const int mx0 = static_cast<int>(std::lround(kMiniMusicMinU * static_cast<float>(tex.width)));
        const int mx1 = static_cast<int>(std::lround(kMiniMusicMaxU * static_cast<float>(tex.width)));
        const int my0 = static_cast<int>(std::lround(kMiniMusicMinV * static_cast<float>(tex.height)));
        const int my1 = static_cast<int>(std::lround(kMiniMusicMaxV * static_cast<float>(tex.height)));
        const int mw = std::max(80, mx1 - mx0);
        const int mh = std::max(56, my1 - my0);

        fillRectRgba(tex, mx0, my0, mw, mh, {10, 18, 32, 246});
        strokeRectRgba(tex, mx0, my0, mw, mh, 2, {88, 174, 240, 242});
        fillRectRgba(tex, mx0 + 2, my0 + 2, (mw - 4) / 2, 4, {48, 198, 255, 255});
        fillRectRgba(tex, mx0 + 2 + (mw - 4) / 2, my0 + 2, (mw - 4) - (mw - 4) / 2, 4, {232, 54, 48, 255});

        // Mini 4-bar EQ indicator on top-left of widget
        const ColorRgba8 eqCol = menu.miniMusicPaused
                                     ? ColorRgba8{235, 178, 72, 232}
                                     : ColorRgba8{72, 238, 198, 255};
        const int eqHeights[4] = {14, 26, 20, 30};
        for (int b = 0; b < 4; ++b) {
            const int bh = menu.miniMusicPaused ? 8 : eqHeights[b];
            fillRectRgba(tex, mx0 + 14 + b * 8, my0 + 44 - bh, 6, bh, eqCol);
        }

        // Status pill on top-right ("BGM" or "PAUSED")
        const std::string statusTag = menu.miniMusicPaused ? "PAUSED" : "BGM";
        const int pillW = menu.miniMusicPaused ? 92 : 62;
        const int pillX = mx1 - pillW - 12;
        const int pillY = my0 + 12;
        const ColorRgba8 pillBg = menu.miniMusicPaused
                                      ? ColorRgba8{66, 46, 16, 240}
                                      : ColorRgba8{16, 56, 62, 240};
        const ColorRgba8 pillFg = menu.miniMusicPaused
                                      ? ColorRgba8{255, 206, 86, 255}
                                      : ColorRgba8{105, 245, 200, 255};
        fillRectRgba(tex, pillX, pillY, pillW, 30, pillBg);
        strokeRectRgba(tex, pillX, pillY, pillW, 30, 2, pillFg);
        drawTextRgba(tex, pillX + (pillW - static_cast<int>(statusTag.size()) * 12 + 2) / 2, pillY + 8,
                     statusTag, 2, pillFg);

        // Track title clipped cleanly between EQ icon and status pill
        const std::string trackTitle =
            menu.miniMusicTrackTitle.empty() ? "GT1 SOUNDTRACK" : menu.miniMusicTrackTitle;
        const int titleX = mx0 + 54;
        const int titleMaxW = std::max(80, pillX - titleX - 12);
        drawTextRgba(tex, titleX, my0 + 20, trackTitle, 2, {245, 250, 255, 255}, titleMaxW);

        // 4 interactive transport buttons mapped 1:1 to getMiniMusicButtonRect(1..4)
        for (int btn = 1; btn <= 4; ++btn) {
            const MiniMusicBtnRect r = getMiniMusicButtonRect(static_cast<uint8_t>(btn));
            const int bx0 = static_cast<int>(std::lround(r.minU * static_cast<float>(tex.width)));
            const int bx1 = static_cast<int>(std::lround(r.maxU * static_cast<float>(tex.width)));
            const int by0 = static_cast<int>(std::lround(r.minVTopDown * static_cast<float>(tex.height)));
            const int by1 = static_cast<int>(std::lround(r.maxVTopDown * static_cast<float>(tex.height)));
            const int bw = std::max(32, bx1 - bx0);
            const int bh = std::max(28, by1 - by0);
            const bool hovered = (menu.miniMusicHoveredBtn == static_cast<uint8_t>(btn));

            ColorRgba8 bBg{18, 28, 44, 242};
            ColorRgba8 bBorder{96, 132, 174, 232};
            ColorRgba8 bFg{238, 246, 255, 255};
            if (btn == 2 && !hovered) {
                bBg = menu.miniMusicPaused ? ColorRgba8{54, 42, 18, 242} : ColorRgba8{18, 48, 66, 242};
                bBorder = menu.miniMusicPaused ? ColorRgba8{235, 186, 74, 238} : ColorRgba8{74, 210, 235, 238};
            }
            if (hovered) {
                bBg = {36, 118, 218, 252};
                bBorder = {150, 240, 255, 255};
                bFg = {255, 255, 255, 255};
            }
            fillRectRgba(tex, bx0, by0, bw, bh, bBg);
            strokeRectRgba(tex, bx0, by0, bw, bh, hovered ? 4 : 2, bBorder);

            const int cx = bx0 + bw / 2;
            const int iconTop = by0 + 10;
            const int labelY = by0 + bh - 24;

            if (btn == 1) {
                fillRectRgba(tex, cx - 16, iconTop + 2, 4, 20, bFg);
                for (int row = 0; row < 20; ++row) {
                    const int span = std::min(row, 19 - row) + 1;
                    fillRectRgba(tex, cx + 12 - span * 2, iconTop + 2 + row, span * 2, 1, bFg);
                }
                drawTextRgba(tex, cx - 24, labelY, "PREV", 2, bFg);
            } else if (btn == 2) {
                if (menu.miniMusicPaused) {
                    for (int row = 0; row < 20; ++row) {
                        const int span = std::min(row, 19 - row) + 1;
                        fillRectRgba(tex, cx - 8, iconTop + 2 + row, span * 2, 1, bFg);
                    }
                    drawTextRgba(tex, cx - 24, labelY, "PLAY", 2, bFg);
                } else {
                    fillRectRgba(tex, cx - 12, iconTop + 2, 8, 20, bFg);
                    fillRectRgba(tex, cx + 4, iconTop + 2, 8, 20, bFg);
                    drawTextRgba(tex, cx - 30, labelY, "PAUSE", 2, bFg);
                }
            } else if (btn == 3) {
                for (int row = 0; row < 20; ++row) {
                    const int span = std::min(row, 19 - row) + 1;
                    fillRectRgba(tex, cx - 12, iconTop + 2 + row, span * 2, 1, bFg);
                }
                fillRectRgba(tex, cx + 12, iconTop + 2, 4, 20, bFg);
                drawTextRgba(tex, cx - 24, labelY, "NEXT", 2, bFg);
            } else {
                fillRectRgba(tex, cx - 16, iconTop + 4, 32, 4, bFg);
                fillRectRgba(tex, cx - 16, iconTop + 12, 24, 4, bFg);
                fillRectRgba(tex, cx - 16, iconTop + 20, 32, 4, bFg);
                drawTextRgba(tex, cx - 18, labelY, "LIB", 2, bFg);
            }
        }
    }

    // Buttons list & rich v8 layouts (exact vertical button bounds 248..988 -> 0.242..0.965)
    constexpr int kBtnAreaTop = 248;
    constexpr int kBtnAreaBottom = 988;

    switch (menu.kind) {
        case MenuPanelKind::BootSplash:
            drawBootSplashScreen(tex, menu);
            break;

        case MenuPanelKind::Loading:
            drawLoadingScreen(tex, menu);
            break;

        case MenuPanelKind::ControlsTutorial:
            drawControlsTutorialScreen(tex, menu);
            break;

        case MenuPanelKind::Showroom: {
            drawMenuButtonColumn(tex, menu, 36, 760, kBtnAreaTop, kBtnAreaBottom);
            drawInfoCardRgba(tex, 816, kBtnAreaTop, tex.width - 852, kBtnAreaBottom - kBtnAreaTop,
                             "VEHICLE SPECIFICATIONS", menu.infoLines, false);
            break;
        }

        case MenuPanelKind::Results: {
            drawMenuButtonColumn(tex, menu, 36, 580, kBtnAreaTop, kBtnAreaBottom);
            drawInfoCardRgba(tex, 640, kBtnAreaTop, tex.width - 676, kBtnAreaBottom - kBtnAreaTop,
                             "FINAL RACE STANDINGS", menu.infoLines, true);
            break;
        }

        case MenuPanelKind::Title: {
            drawMenuButtonColumn(tex, menu, 676, tex.width - 716, kBtnAreaTop, kBtnAreaBottom);

            // Clean GT1 crest badge on top-left hero box
            fillRectRgba(tex, 40, kBtnAreaTop, 604, 364, {12, 18, 30, 238});
            strokeRectRgba(tex, 40, kBtnAreaTop, 604, 364, 4, {76, 134, 218, 235});
            if (hasCleanLogo) {
                blitRgbaBilinear(tex, *menu.titleLogoArtwork, 72, kBtnAreaTop + 36, 540, 216, 1.0f);
            } else {
                drawSlantedParallelogram(tex, 136, kBtnAreaTop + 52, 172, 152, 32, {36, 122, 235, 255});
                drawSlantedParallelogram(tex, 332, kBtnAreaTop + 52, 172, 152, 32, {225, 40, 38, 255});
                drawTextRgba(tex, 192, kBtnAreaTop + 96, "G", 10, {252, 252, 255, 255});
                drawTextRgba(tex, 388, kBtnAreaTop + 96, "T", 10, {252, 252, 255, 255});
            }
            drawTextRgba(tex, 84, kBtnAreaTop + 282, "GRAN TURISMO VR", 4, {248, 250, 255, 255}, 520);
            drawTextRgba(tex, 108, kBtnAreaTop + 328, "CLEAN EDITION  •  90HZ QUEST 3", 2, {160, 215, 255, 255}, 480);

            fillRectRgba(tex, 40, 632, 604, kBtnAreaBottom - 632, {10, 14, 24, 228});
            strokeRectRgba(tex, 40, 632, 604, kBtnAreaBottom - 632, 2, {132, 148, 172, 210});
            fillRectRgba(tex, 44, 636, 296, 6, {225, 40, 38, 255});
            fillRectRgba(tex, 340, 636, 296, 6, {36, 122, 235, 255});
            drawTextRgba(tex, 68, 662, "GRAN TURISMO (1997)", 4, {248, 250, 255, 255}, 548);
            drawTextRgba(tex, 68, 714, "THE REAL DRIVING SIMULATOR", 2, {170, 218, 255, 255}, 548);
            drawTextRgba(tex, 68, 766, "• 339 Cars + Custom Paint/Rims", 2, {226, 236, 250, 255}, 548);
            drawTextRgba(tex, 68, 804, "• 63 GT1 Tracks & 6-Car AI", 2, {226, 236, 250, 255}, 548);
            drawTextRgba(tex, 68, 842, "• Live Cab, 20 Charms & Gloves", 2, {226, 236, 250, 255}, 548);
            drawTextRgba(tex, 68, 880, "• Movable / Resizable VR Menus", 2, {226, 236, 250, 255}, 548);
            drawTextRgba(tex, 68, 932, "Drag Top Bar / Corner Handle", 2, {248, 218, 124, 255}, 548);
            break;
        }

        case MenuPanelKind::Customize: {
            // Wide 62% button column so large scale=3 customization labels never truncate!
            drawMenuButtonColumn(tex, menu, 36, 948, kBtnAreaTop, kBtnAreaBottom);
            drawInfoCardRgba(tex, 1004, kBtnAreaTop, tex.width - 1040, kBtnAreaBottom - kBtnAreaTop,
                             "LIVE BUILD", menu.infoLines, false);
            const int tipY = kBtnAreaBottom - 134;
            fillRectRgba(tex, 1018, tipY, tex.width - 1068, 118, {18, 30, 48, 232});
            strokeRectRgba(tex, 1018, tipY, tex.width - 1068, 118, 2, {74, 152, 232, 220});
            drawTextRgba(tex, 1034, tipY + 14, "QUICK TIPS", 2, {252, 214, 102, 255});
            drawTextRgba(tex, 1034, tipY + 42, "STICK L/R: STEP VALUES", 2, {220, 238, 255, 255}, tex.width - 1100);
            drawTextRgba(tex, 1034, tipY + 66, "TOP BAR: DRAG WINDOW", 2, {178, 218, 255, 255}, tex.width - 1100);
            drawTextRgba(tex, 1034, tipY + 90, "CORNER: RESIZE WINDOW", 2, {178, 218, 255, 255}, tex.width - 1100);
            break;
        }

        case MenuPanelKind::Music: {
            drawMenuButtonColumn(tex, menu, 36, 916, kBtnAreaTop, kBtnAreaBottom);
            drawInfoCardRgba(tex, 972, kBtnAreaTop, tex.width - 1008, kBtnAreaBottom - kBtnAreaTop,
                             "AUDIO DECK", menu.infoLines, false);
            // Stylized equalizer bars at bottom of audio card
            for (int b = 0; b < 14; ++b) {
                const int bh = 28 + ((b * 34 + 14) % 76);
                const ColorRgba8 eqCol = (b < 7) ? ColorRgba8{65, 198, 255, 235} : ColorRgba8{238, 78, 72, 235};
                fillRectRgba(tex, 996 + b * 34, kBtnAreaBottom - 32 - bh, 22, bh, eqCol);
            }
            break;
        }

        case MenuPanelKind::Standard:
        default: {
            if (!menu.infoLines.empty()) {
                drawMenuButtonColumn(tex, menu, 36, 860, kBtnAreaTop, kBtnAreaBottom);
                drawInfoCardRgba(tex, 916, kBtnAreaTop, tex.width - 952, kBtnAreaBottom - kBtnAreaTop,
                                 "DETAILS", menu.infoLines, false);
            } else {
                drawMenuButtonColumn(tex, menu, 40, tex.width - 80, kBtnAreaTop, kBtnAreaBottom);
            }
            break;
        }
    }

    // Bottom-right resize handle (u >= 0.90, vTopDown >= 0.90 -> x >= 1382, y >= 922)
    if (menu.showWindowChrome) {
        const bool active = menu.resizeHandleHovered || menu.resizeDragging;
        const ColorRgba8 gripCol = menu.resizeDragging
                                       ? ColorRgba8{255, 210, 75, 255}
                                       : (active ? ColorRgba8{110, 228, 255, 255} : ColorRgba8{152, 174, 206, 224});
        if (active) {
            fillRectRgba(tex, 1384, 932, 144, 84, {22, 48, 86, 238});
            strokeRectRgba(tex, 1384, 932, 144, 84, 4, gripCol);
            const int pct = static_cast<int>(std::lround(std::clamp(menu.windowScale, 0.5f, 2.0f) * 100.0f));
            drawTextRgba(tex, 1400, 946, std::to_string(pct) + "%", 2, gripCol);
        }
        drawLineRgba(tex, 1484.0f, 1012.0f, 1524.0f, 972.0f, 4.0f, gripCol);
        drawLineRgba(tex, 1498.0f, 1012.0f, 1524.0f, 986.0f, 4.0f, gripCol);
        drawLineRgba(tex, 1512.0f, 1012.0f, 1524.0f, 1000.0f, 4.0f, gripCol);
    }

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildEnvironmentMapTexture(const ColorRgba8& skyColor, const ColorRgba8& groundColor) {
    RgbaTexture tex{};
    tex.width = 256;
    tex.height = 128;
    tex.rgba.resize(static_cast<size_t>(tex.width) * tex.height * 4);

    const Vec3 sunDir = Vec3{0.45f, 0.72f, -0.52f}.normalized();
    for (int y = 0; y < tex.height; ++y) {
        // OpenGL row 0 = bottom (v = 0, -Y ground), row height-1 = top (v = 1, +Y zenith)
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(tex.height);
        const float elev = (v - 0.5f) * kPi;  // [-pi/2, +pi/2]
        const float sinE = std::sin(elev);
        const float cosE = std::cos(elev);

        for (int x = 0; x < tex.width; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(tex.width);
            const float azim = (u - 0.5f) * 2.0f * kPi;
            const Vec3 dir{cosE * std::sin(azim), sinE, -cosE * std::cos(azim)};

            float r = 0.0f, g = 0.0f, b = 0.0f;
            if (sinE >= 0.0f) {
                const float horizonBlend = std::pow(1.0f - sinE, 3.0f);
                const float band = 0.5f + 0.5f * std::sin(azim * 3.0f) * horizonBlend;
                r = skyColor.r * (1.0f - horizonBlend) + (215.0f + 25.0f * band) * horizonBlend;
                g = skyColor.g * (1.0f - horizonBlend) + (225.0f + 20.0f * band) * horizonBlend;
                b = skyColor.b * (1.0f - horizonBlend) + 245.0f * horizonBlend;
            } else {
                const float groundBlend = std::clamp(-sinE * 2.5f, 0.0f, 1.0f);
                r = 165.0f * (1.0f - groundBlend) + groundColor.r * groundBlend;
                g = 170.0f * (1.0f - groundBlend) + groundColor.g * groundBlend;
                b = 178.0f * (1.0f - groundBlend) + groundColor.b * groundBlend;
            }

            // Crisp GT1 specular sun & cloud streaks
            const float sunDot = std::max(0.0f, dir.dot(sunDir));
            const float sunGlow = std::pow(sunDot, 48.0f) * 240.0f + std::pow(sunDot, 6.0f) * 45.0f;
            r = std::clamp(r + sunGlow, 0.0f, 255.0f);
            g = std::clamp(g + sunGlow * 0.95f, 0.0f, 255.0f);
            b = std::clamp(b + sunGlow * 0.85f, 0.0f, 255.0f);

            const size_t idx = (static_cast<size_t>(y) * tex.width + x) * 4;
            tex.rgba[idx + 0] = static_cast<uint8_t>(r);
            tex.rgba[idx + 1] = static_cast<uint8_t>(g);
            tex.rgba[idx + 2] = static_cast<uint8_t>(b);
            tex.rgba[idx + 3] = 255;
        }
    }
    return tex;
}

RgbaTexture buildShowroomEnvironmentMapTexture() {
    RgbaTexture tex{};
    tex.width = 256;
    tex.height = 128;
    tex.rgba.resize(static_cast<size_t>(tex.width) * tex.height * 4);

    for (int y = 0; y < tex.height; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(tex.height);
        const float elev = (v - 0.5f) * kPi;
        const float sinE = std::sin(elev);

        for (int x = 0; x < tex.width; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(tex.width);
            const float azim = (u - 0.5f) * 2.0f * kPi;

            // Dark charcoal garage studio with crisp overhead & side softbox light strips
            float r = 18.0f;
            float g = 22.0f;
            float b = 32.0f;
            if (sinE > 0.0f) {
                const float overhead = std::pow(sinE, 0.7f);
                const float stripWave = 0.5f + 0.5f * std::cos(azim * 2.0f);
                const float softbox = (sinE > 0.35f && sinE < 0.85f) ? (std::pow(stripWave, 4.0f) * 215.0f) : 0.0f;
                const float keyStrip = (std::abs(sinE - 0.24f) < 0.07f) ? (120.0f * (0.5f + 0.5f * std::sin(azim * 3.0f))) : 0.0f;
                r += 24.0f * overhead + softbox * 0.96f + keyStrip * 0.75f;
                g += 32.0f * overhead + softbox * 0.98f + keyStrip * 0.88f;
                b += 54.0f * overhead + softbox * 1.00f + keyStrip * 1.00f;
            } else {
                const float rim = std::pow(1.0f - std::min(1.0f, -sinE * 3.0f), 2.0f);
                r += 20.0f * rim;
                g += 28.0f * rim;
                b += 46.0f * rim;
            }

            const size_t idx = (static_cast<size_t>(y) * tex.width + x) * 4;
            tex.rgba[idx + 0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 255.0f));
            tex.rgba[idx + 1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 255.0f));
            tex.rgba[idx + 2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 255.0f));
            tex.rgba[idx + 3] = 255;
        }
    }
    return tex;
}

SubMesh buildShowroomStudioFloorMesh() {
    SubMesh sm{};
    const int rings = 12;
    const int slices = 48;
    const float maxR = 16.0f;
    const float floorY = -0.025f;

    sm.vertices.push_back(Vertex{{0.0f, floorY, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, {34, 42, 58, 255}, 0.22f});
    for (int r = 1; r <= rings; ++r) {
        const float t = static_cast<float>(r) / static_cast<float>(rings);
        const float rad = maxR * (t * t);
        const float shade = 1.0f - t * 0.78f;
        const uint8_t cr = static_cast<uint8_t>(10.0f + 26.0f * shade);
        const uint8_t cg = static_cast<uint8_t>(13.0f + 31.0f * shade);
        const uint8_t cb = static_cast<uint8_t>(20.0f + 42.0f * shade);
        const float envW = 0.26f * shade;
        for (int s = 0; s <= slices; ++s) {
            const float a = (static_cast<float>(s) / static_cast<float>(slices)) * 2.0f * kPi;
            const float x = rad * std::cos(a);
            const float z = rad * std::sin(a);
            sm.vertices.push_back(Vertex{{x, floorY, z}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, {cr, cg, cb, 255}, envW});
        }
    }

    const uint32_t stride = static_cast<uint32_t>(slices + 1);
    for (int s = 0; s < slices; ++s) {
        sm.indices.push_back(0);
        sm.indices.push_back(1u + static_cast<uint32_t>(s + 1));
        sm.indices.push_back(1u + static_cast<uint32_t>(s));
    }
    for (int r = 1; r < rings; ++r) {
        const uint32_t row0 = 1u + static_cast<uint32_t>(r - 1) * stride;
        const uint32_t row1 = row0 + stride;
        for (int s = 0; s < slices; ++s) {
            const uint32_t i00 = row0 + static_cast<uint32_t>(s);
            const uint32_t i10 = i00 + 1;
            const uint32_t i01 = row1 + static_cast<uint32_t>(s);
            const uint32_t i11 = i01 + 1;
            sm.indices.push_back(i00);
            sm.indices.push_back(i10);
            sm.indices.push_back(i11);
            sm.indices.push_back(i00);
            sm.indices.push_back(i11);
            sm.indices.push_back(i01);
        }
    }
    return sm;
}

SubMesh buildShowroomTurntableMesh() {
    SubMesh sm{};
    constexpr int kSlices = 64;
    const float topY = 0.02f;
    const float botY = -0.025f;
    const float innerR = 2.48f;
    const float outerR = 2.66f;
    const float rimOuterR = 2.74f;

    // Top carbon deck: center vertex + concentric rings with subtle radial panel spokes so spin is obvious
    sm.vertices.push_back(Vertex{{0.0f, topY, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, {32, 36, 44, 255}, 0.25f});
    auto addTopRing = [&](float r, ColorRgba8 baseCol, ColorRgba8 spokeCol, float envW) {
        const uint32_t startIdx = static_cast<uint32_t>(sm.vertices.size());
        for (int i = 0; i <= kSlices; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(kSlices)) * 2.0f * kPi;
            const float x = r * std::cos(a);
            const float z = r * std::sin(a);
            const bool isSpoke = (i % 8 == 0);
            const ColorRgba8 c = isSpoke ? spokeCol : baseCol;
            sm.vertices.push_back(Vertex{{x, topY, z}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, c, envW});
        }
        return startIdx;
    };

    const uint32_t rMid = addTopRing(1.45f, {38, 43, 52, 255}, {58, 72, 92, 255}, 0.35f);
    const uint32_t rDeck = addTopRing(innerR, {44, 50, 62, 255}, {76, 118, 175, 255}, 0.42f);
    const uint32_t rTrim = addTopRing(outerR, {118, 134, 158, 255}, {180, 215, 255, 255}, 0.78f);

    for (int i = 0; i < kSlices; ++i) {
        sm.indices.push_back(0);
        sm.indices.push_back(rMid + static_cast<uint32_t>(i + 1));
        sm.indices.push_back(rMid + static_cast<uint32_t>(i));
    }
    auto connectRings = [&](uint32_t a0, uint32_t b0) {
        for (int i = 0; i < kSlices; ++i) {
            const uint32_t i00 = a0 + static_cast<uint32_t>(i);
            const uint32_t i10 = i00 + 1;
            const uint32_t i01 = b0 + static_cast<uint32_t>(i);
            const uint32_t i11 = i01 + 1;
            sm.indices.push_back(i00);
            sm.indices.push_back(i11);
            sm.indices.push_back(i10);
            sm.indices.push_back(i00);
            sm.indices.push_back(i01);
            sm.indices.push_back(i11);
        }
    };
    connectRings(rMid, rDeck);
    connectRings(rDeck, rTrim);

    // Beveled outer glowing LED accent skirt dropping to studio floor
    const uint32_t skirtTop = static_cast<uint32_t>(sm.vertices.size());
    for (int i = 0; i <= kSlices; ++i) {
        const float a = (static_cast<float>(i) / static_cast<float>(kSlices)) * 2.0f * kPi;
        const float c = std::cos(a), s = std::sin(a);
        const Vec3 n = Vec3{c, 0.35f, s}.normalized();
        sm.vertices.push_back(Vertex{{outerR * c, topY, outerR * s}, n, {0.0f, 1.0f}, {70, 175, 255, 255}, 0.65f});
    }
    const uint32_t skirtBot = static_cast<uint32_t>(sm.vertices.size());
    for (int i = 0; i <= kSlices; ++i) {
        const float a = (static_cast<float>(i) / static_cast<float>(kSlices)) * 2.0f * kPi;
        const float c = std::cos(a), s = std::sin(a);
        const Vec3 n = Vec3{c, 0.25f, s}.normalized();
        sm.vertices.push_back(Vertex{{rimOuterR * c, botY, rimOuterR * s}, n, {0.0f, 0.0f}, {22, 42, 72, 255}, 0.30f});
    }
    for (int i = 0; i < kSlices; ++i) {
        const uint32_t i00 = skirtTop + static_cast<uint32_t>(i);
        const uint32_t i10 = i00 + 1;
        const uint32_t i01 = skirtBot + static_cast<uint32_t>(i);
        const uint32_t i11 = i01 + 1;
        sm.indices.push_back(i00);
        sm.indices.push_back(i10);
        sm.indices.push_back(i11);
        sm.indices.push_back(i00);
        sm.indices.push_back(i11);
        sm.indices.push_back(i01);
    }
    return sm;
}

SubMesh buildHorizonGroundMesh() {
    SubMesh sm{};
    constexpr int kSlices = 48;
    const float rInner = 220.0f;
    const float rOuter = 1280.0f;
    const float y = -28.0f;

    sm.vertices.push_back(Vertex{{0.0f, y, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, {72, 82, 70, 255}, 0.0f});
    auto addRing = [&](float r, ColorRgba8 c) {
        const uint32_t base = static_cast<uint32_t>(sm.vertices.size());
        for (int i = 0; i <= kSlices; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(kSlices)) * 2.0f * kPi;
            sm.vertices.push_back(Vertex{{r * std::cos(a), y, r * std::sin(a)}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, c, 0.0f});
        }
        return base;
    };
    const uint32_t r0 = addRing(rInner, {76, 86, 74, 255});
    const uint32_t r1 = addRing(rOuter, {145, 160, 175, 255});

    for (int i = 0; i < kSlices; ++i) {
        sm.indices.push_back(0);
        sm.indices.push_back(r0 + static_cast<uint32_t>(i + 1));
        sm.indices.push_back(r0 + static_cast<uint32_t>(i));
    }
    for (int i = 0; i < kSlices; ++i) {
        const uint32_t a0 = r0 + static_cast<uint32_t>(i);
        const uint32_t a1 = a0 + 1;
        const uint32_t b0 = r1 + static_cast<uint32_t>(i);
        const uint32_t b1 = b0 + 1;
        sm.indices.push_back(a0);
        sm.indices.push_back(b1);
        sm.indices.push_back(a1);
        sm.indices.push_back(a0);
        sm.indices.push_back(b0);
        sm.indices.push_back(b1);
    }
    return sm;
}

RgbaTexture buildBuiltinDecalTexture(int index, int customNumber) {
    RgbaTexture tex{};
    if (index <= 0) {
        return tex;
    }
    tex.width = 256;
    tex.height = 256;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 0);

    switch (index) {
        case 1: {
            // GT Racing Stripes: crisp twin center stripes + red/blue pinlines
            fillRectRgba(tex, 88, 6, 32, 244, {245, 248, 255, 242});
            fillRectRgba(tex, 136, 6, 32, 244, {245, 248, 255, 242});
            fillRectRgba(tex, 76, 6, 8, 244, {225, 42, 38, 238});
            fillRectRgba(tex, 172, 6, 8, 244, {36, 126, 238, 238});
            break;
        }
        case 2: {
            // #77 Motorsport Roundel
            drawCircleRgba(tex, 128, 128, 108, {18, 22, 28, 245});
            drawCircleRgba(tex, 128, 128, 98, {248, 248, 252, 248});
            drawCircleRgba(tex, 128, 128, 92, {220, 42, 38, 235});
            drawCircleRgba(tex, 128, 128, 84, {248, 248, 252, 250});
            drawTextRgba(tex, 60, 72, "77", 12, {18, 22, 30, 255});
            drawTextRgba(tex, 86, 178, "TURISMO", 2, {34, 105, 220, 255});
            break;
        }
        case 3: {
            // Rising Sun motorsport emblem
            for (int y = 0; y < 256; ++y) {
                for (int x = 0; x < 256; ++x) {
                    const float dx = static_cast<float>(x - 128);
                    const float dy = static_cast<float>(y - 128);
                    const float r = std::hypot(dx, dy);
                    if (r > 118.0f) continue;
                    const float ang = std::atan2(dy, dx);
                    const int sector = static_cast<int>(std::floor((ang + kPi) / (kPi / 8.0f)));
                    const bool redRay = (r < 44.0f) || ((sector & 1) == 0);
                    const float alphaFade = std::clamp((118.0f - r) / 10.0f, 0.0f, 1.0f);
                    const uint8_t a = static_cast<uint8_t>(235.0f * alphaFade);
                    if (redRay) {
                        blendPixelRgba(tex, x, y, {220, 32, 36, a});
                    } else {
                        blendPixelRgba(tex, x, y, {246, 246, 250, static_cast<uint8_t>(a * 0.85f)});
                    }
                }
            }
            break;
        }
        case 4: {
            // Carbon Racing Crest + GT chevrons
            fillRectRgba(tex, 42, 36, 172, 184, {22, 26, 34, 238});
            strokeRectRgba(tex, 42, 36, 172, 184, 5, {195, 208, 228, 248});
            fillRectRgba(tex, 52, 48, 72, 64, {36, 122, 235, 245});
            fillRectRgba(tex, 132, 48, 72, 64, {225, 40, 38, 245});
            drawTextRgba(tex, 74, 58, "G", 5, {252, 252, 255, 255});
            drawTextRgba(tex, 154, 58, "T", 5, {252, 252, 255, 255});
            drawLineRgba(tex, 58.0f, 140.0f, 128.0f, 168.0f, 8.0f, {240, 195, 70, 245});
            drawLineRgba(tex, 198.0f, 140.0f, 128.0f, 168.0f, 8.0f, {240, 195, 70, 245});
            drawTextRgba(tex, 72, 182, "TURISMO VR", 2, {235, 242, 255, 255});
            break;
        }
        case 5: {
            // Twin Viper Wide Stripes: aggressive broad double stripes with dark outline & metallic sheen
            fillRectRgba(tex, 38, 4, 78, 248, {20, 24, 32, 242});
            fillRectRgba(tex, 140, 4, 78, 248, {20, 24, 32, 242});
            fillRectRgba(tex, 44, 4, 66, 248, {244, 246, 252, 248});
            fillRectRgba(tex, 146, 4, 66, 248, {244, 246, 252, 248});
            // Subtle inner silver sheen & center pinlines
            fillRectRgba(tex, 52, 4, 14, 248, {210, 222, 238, 125});
            fillRectRgba(tex, 154, 4, 14, 248, {210, 222, 238, 125});
            fillRectRgba(tex, 121, 4, 4, 248, {225, 42, 38, 220});
            fillRectRgba(tex, 131, 4, 4, 248, {225, 42, 38, 220});
            break;
        }
        case 6: {
            // JDM Touge Katana Slash Banner: diagonal carbon sash + crimson/white blade slash + TOUGE SPEC
            for (int y = 0; y < 256; ++y) {
                for (int x = 0; x < 256; ++x) {
                    const float diag = static_cast<float>(x) * 0.62f + static_cast<float>(y) * 0.78f - 178.0f;
                    if (std::abs(diag) < 58.0f) {
                        const bool carbonCheck = (((x / 4) + (y / 4)) & 1) == 0;
                        const uint8_t c = carbonCheck ? 24 : 34;
                        blendPixelRgba(tex, x, y, {c, static_cast<uint8_t>(c + 3), static_cast<uint8_t>(c + 8), 238});
                    }
                    if (std::abs(diag + 34.0f) < 6.0f || std::abs(diag - 34.0f) < 6.0f) {
                        blendPixelRgba(tex, x, y, {228, 38, 42, 248});
                    }
                    if (std::abs(diag - 44.0f) < 3.0f) {
                        blendPixelRgba(tex, x, y, {245, 202, 72, 245});
                    }
                }
            }
            // Razor-sharp white/silver katana sweep
            drawLineRgba(tex, 16.0f, 224.0f, 236.0f, 44.0f, 16.0f, {246, 248, 255, 250});
            drawLineRgba(tex, 20.0f, 232.0f, 242.0f, 52.0f, 5.0f, {225, 36, 40, 248});
            drawLineRgba(tex, 14.0f, 214.0f, 230.0f, 36.0f, 3.0f, {165, 210, 255, 235});
            fillRectRgba(tex, 38, 198, 180, 34, {14, 18, 26, 236});
            strokeRectRgba(tex, 38, 198, 180, 34, 2, {228, 42, 42, 248});
            drawTextRgba(tex, 68, 208, "TOUGE SPEC", 2, {248, 250, 255, 255});
            break;
        }
        case 7: {
            // Checkered Flag Diagonal Tear: waving high-contrast racing checks with crimson ribbon border
            for (int y = 0; y < 256; ++y) {
                for (int x = 0; x < 256; ++x) {
                    const float fx = static_cast<float>(x);
                    const float fy = static_cast<float>(y);
                    const float wave = std::sin(fx * 0.045f) * 14.0f;
                    const float band = (fy - 220.0f + fx * 0.72f) + wave;
                    if (band < -64.0f || band > 64.0f) continue;
                    const float edge = 64.0f - std::abs(band);
                    const uint8_t alpha = static_cast<uint8_t>(std::clamp(edge * 28.0f, 0.0f, 248.0f));
                    if (edge < 8.0f) {
                        blendPixelRgba(tex, x, y, {225, 36, 38, alpha});
                        continue;
                    }
                    const int cx = static_cast<int>(std::floor((fx + wave * 0.5f) / 22.0f));
                    const int cy = static_cast<int>(std::floor((fy + wave) / 22.0f));
                    const bool whiteSq = ((cx + cy) & 1) == 0;
                    if (whiteSq) {
                        blendPixelRgba(tex, x, y, {248, 250, 255, alpha});
                    } else {
                        blendPixelRgba(tex, x, y, {16, 20, 28, alpha});
                    }
                }
            }
            break;
        }
        case 8: {
            // Racing Flame Blade: sharp sweeping 5-tongue motorsport flames (crimson -> orange -> gold)
            for (int y = 0; y < 256; ++y) {
                const float ny = static_cast<float>(y) / 255.0f;  // 0 top (tips) -> 1 bottom (base)
                for (int x = 0; x < 256; ++x) {
                    const float nx = (static_cast<float>(x) - 128.0f) / 116.0f;
                    const float ax = std::abs(nx);
                    // Sharp S-curved racing flame licks
                    const float sway = 0.08f * std::sin(ny * 7.5f);
                    const float dCenter = std::abs(nx - sway * 0.55f);
                    const float dMid = std::abs(ax - (0.42f + 0.08f * (1.0f - ny) - sway * 0.45f));
                    const float dOuter = std::abs(ax - (0.78f + 0.06f * (1.0f - ny) + sway * 0.35f));

                    const float tipCenter = 0.05f + 1.45f * std::pow(dCenter, 0.72f);
                    const float tipMid = 0.16f + 1.65f * std::pow(dMid, 0.72f);
                    const float tipOuter = 0.32f + 1.85f * std::pow(dOuter, 0.72f);
                    const float flameTop = std::min({tipCenter, tipMid, tipOuter});
                    const float mask = ny - flameTop;
                    if (mask <= 0.0f || ax > 0.98f || ny > 0.97f) continue;
                    const float edgeA = std::clamp(mask * 36.0f, 0.0f, 1.0f);
                    const uint8_t a = static_cast<uint8_t>(248.0f * edgeA);
                    if (mask < 0.075f) {
                        blendPixelRgba(tex, x, y, {205, 22, 24, a});
                    } else if (mask < 0.22f) {
                        blendPixelRgba(tex, x, y, {245, 98, 20, a});
                    } else {
                        blendPixelRgba(tex, x, y, {255, 218, 52, a});
                    }
                }
            }
            break;
        }
        case 9: {
            // Generic Motorsport Contingency Stack (100% original generic names, zero real trademarks)
            struct BadgeRow {
                const char* text;
                ColorRgba8 bg;
                ColorRgba8 border;
                ColorRgba8 fg;
            };
            const BadgeRow rows[5] = {
                {"TURISMO", {18, 52, 118, 244}, {230, 52, 48, 255}, {250, 252, 255, 255}},
                {"APEX",    {24, 26, 32, 244},  {245, 198, 52, 255}, {255, 215, 78, 255}},
                {"SPEC-R",  {168, 24, 28, 244}, {245, 248, 255, 255}, {252, 252, 255, 255}},
                {"STAGE-3", {14, 34, 48, 244},  {64, 212, 245, 255}, {145, 242, 255, 255}},
                {"90HZ VR", {26, 30, 40, 244},  {185, 198, 218, 255}, {235, 242, 252, 255}},
            };
            fillRectRgba(tex, 24, 12, 208, 232, {10, 12, 18, 210});
            strokeRectRgba(tex, 24, 12, 208, 232, 2, {120, 136, 160, 225});
            for (int i = 0; i < 5; ++i) {
                const int ry = 20 + i * 44;
                fillRectRgba(tex, 34, ry, 188, 36, rows[i].bg);
                strokeRectRgba(tex, 34, ry, 188, 36, 2, rows[i].border);
                fillRectRgba(tex, 36, ry + 2, 8, 32, rows[i].border);
                const int len = static_cast<int>(std::strlen(rows[i].text));
                const int tx = 48 + std::max(0, (168 - len * 12) / 2);
                drawTextRgba(tex, tx, ry + 11, rows[i].text, 2, rows[i].fg, 172);
            }
            break;
        }
        case 10:
        default: {
            // Custom Racing Number Roundel (#00..#99)
            const int clampedNum = std::clamp(customNumber, 0, 99);
            char numBuf[8];
            std::snprintf(numBuf, sizeof(numBuf), "%02d", clampedNum);

            drawCircleRgba(tex, 128, 128, 114, {16, 20, 28, 250});
            drawCircleRgba(tex, 128, 128, 105, {248, 250, 255, 252});
            drawCircleRgba(tex, 128, 128, 97, {34, 112, 228, 245});
            drawCircleRgba(tex, 128, 128, 90, {250, 250, 254, 252});

            // Top GT class stripe + bottom crimson motorsport accent
            fillRectRgba(tex, 68, 42, 120, 18, {20, 24, 34, 246});
            fillRectRgba(tex, 68, 59, 60, 3, {36, 122, 235, 255});
            fillRectRgba(tex, 128, 59, 60, 3, {225, 40, 38, 255});
            drawTextRgba(tex, 104, 47, "GT CLASS", 1, {245, 248, 255, 255});

            // Giant high-contrast racing number centered in roundel
            drawTextRgba(tex, 64, 84, numBuf, 12, {185, 195, 212, 220});
            drawTextRgba(tex, 61, 81, numBuf, 12, {14, 18, 26, 255});

            fillRectRgba(tex, 74, 174, 108, 24, {220, 38, 38, 248});
            drawTextRgba(tex, 87, 179, "TURISMO", 2, {252, 252, 255, 255});
            break;
        }
    }

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildCountdownHudTexture(int stage) {
    RgbaTexture tex{};
    tex.width = 512;
    tex.height = 192;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 0);

    fillRectRgba(tex, 4, 4, tex.width - 8, tex.height - 8, {12, 16, 26, 224});
    const bool isGo = (stage <= 0);
    const ColorRgba8 borderCol = isGo ? ColorRgba8{65, 240, 120, 255} : ColorRgba8{235, 70, 55, 255};
    strokeRectRgba(tex, 4, 4, tex.width - 8, tex.height - 8, 3, borderCol);

    // 3 classic Gran Turismo starting gantry lamps
    const int litCount = isGo ? 3 : std::clamp(4 - stage, 1, 3);
    for (int i = 0; i < 3; ++i) {
        const int cx = 110 + i * 90;
        const int cy = 62;
        drawCircleRgba(tex, cx, cy, 30, {28, 34, 44, 255});
        if (isGo) {
            drawCircleRgba(tex, cx, cy, 24, {55, 235, 110, 255});
            drawCircleRgba(tex, cx, cy, 13, {195, 255, 210, 255});
        } else if (i < litCount) {
            drawCircleRgba(tex, cx, cy, 24, {245, 50, 42, 255});
            drawCircleRgba(tex, cx, cy, 13, {255, 175, 150, 255});
        } else {
            drawCircleRgba(tex, cx, cy, 24, {48, 22, 24, 255});
        }
    }

    if (isGo) {
        drawTextRgba(tex, 376, 36, "GO!", 6, {90, 255, 145, 255});
        drawTextRgba(tex, 86, 136, "GREEN FLAG — FULL THROTTLE!", 2, {215, 255, 225, 255});
    } else {
        const std::string num = std::to_string(std::clamp(stage, 1, 3));
        drawTextRgba(tex, 404, 34, num, 7, {255, 215, 95, 255});
        drawTextRgba(tex, 58, 136, "HOLD R2 TO REV — LAUNCH ON GREEN!", 2, {240, 230, 190, 255});
    }

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildControlsHintHudTexture() {
    RgbaTexture tex{};
    tex.width = 1024;
    tex.height = 88;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 0);

    fillRectRgba(tex, 2, 2, tex.width - 4, tex.height - 4, {12, 18, 30, 214});
    strokeRectRgba(tex, 2, 2, tex.width - 4, tex.height - 4, 2, {75, 165, 245, 235});
    drawTextRgba(tex, 24, 14, "R2: GAS  |  L2: BRAKE (HOLD=REV)  |  STICK / GRIP WHEEL: STEER", 2,
                 {240, 248, 255, 255}, tex.width - 48);
    drawTextRgba(tex, 24, 48, "A/B: SHIFT  |  STICK CLICK: RECENTER  |  X+STICKS: SEAT  |  Y/MENU: PAUSE", 2,
                 {155, 215, 255, 255}, tex.width - 48);

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildRaceTimingHudTexture(const CockpitTelemetry& telemetry) {
    RgbaTexture tex{};
    tex.width = 512;
    tex.height = 160;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 0);

    // Smoked translucent motorsport glass pod + metallic hairline + GT1 top stripe
    fillRectRgba(tex, 4, 4, tex.width - 8, tex.height - 8, {8, 12, 20, 174});
    fillRectRgba(tex, 4, 4, (tex.width - 8) / 2, 4, {225, 42, 38, 245});
    fillRectRgba(tex, 4 + (tex.width - 8) / 2, 4, (tex.width - 8) / 2, 4, {36, 126, 238, 245});
    strokeRectRgba(tex, 4, 4, tex.width - 8, tex.height - 8, 1, {145, 165, 195, 185});

    // Left Position Badge ("1ST / 6")
    const int rank = std::clamp(telemetry.rank, 1, 99);
    const int total = std::max(rank, telemetry.totalCars);
    const char* suffix = "TH";
    if (rank % 100 < 11 || rank % 100 > 13) {
        if (rank % 10 == 1) suffix = "ST";
        else if (rank % 10 == 2) suffix = "ND";
        else if (rank % 10 == 3) suffix = "RD";
    }
    ColorRgba8 rankCol{220, 232, 248, 255};
    if (rank == 1) rankCol = {255, 212, 68, 255};
    else if (rank == 2) rankCol = {228, 236, 250, 255};
    else if (rank == 3) rankCol = {242, 166, 98, 255};

    char rankBuf[16];
    std::snprintf(rankBuf, sizeof(rankBuf), "%d", rank);
    drawTextRgba(tex, 20, 32, rankBuf, 7, rankCol);
    drawTextRgba(tex, 66, 36, suffix, 3, rankCol);
    char totBuf[16];
    std::snprintf(totBuf, sizeof(totBuf), "/ %d", total);
    drawTextRgba(tex, 26, 102, "POS", 2, {135, 168, 208, 240});
    drawTextRgba(tex, 74, 102, totBuf, 2, {188, 204, 228, 240});

    // Subtle vertical separator
    fillRectRgba(tex, 146, 18, 2, tex.height - 36, {120, 142, 175, 130});

    // Right column: LAP, LIVE TIME, BEST TIME
    char lapBuf[32];
    if (telemetry.totalLaps > 0) {
        std::snprintf(lapBuf, sizeof(lapBuf), "LAP  %d / %d",
                      std::max(1, telemetry.currentLap), telemetry.totalLaps);
    } else {
        std::snprintf(lapBuf, sizeof(lapBuf), "LAP  %d   TIME TRIAL", std::max(1, telemetry.currentLap));
    }
    drawTextRgba(tex, 168, 20, lapBuf, 3, {244, 248, 255, 255}, 328);

    const std::string curT = formatLapTimer(telemetry.lapTimeSec);
    const std::string bestT = formatLapTimer(telemetry.bestLapTimeSec);
    drawTextRgba(tex, 168, 66, "TIME", 2, {125, 188, 245, 245});
    drawTextRgba(tex, 244, 62, curT, 3, {150, 255, 208, 255});

    drawTextRgba(tex, 168, 112, "BEST", 2, {158, 174, 198, 235});
    drawTextRgba(tex, 244, 108, bestT, 3, {226, 234, 246, 245});

    flipRgbaVertical(tex);
    return tex;
}

MinimapBakeData bakeCourseMinimapBase(const CourseModel& course) {
    MinimapBakeData data{};
    constexpr int kSize = 256;
    data.baseTex.width = kSize;
    data.baseTex.height = kSize;
    data.baseTex.rgba.assign(static_cast<size_t>(kSize) * kSize * 4, 0);

    // Translucent smoked glass backing + subtle corner brackets
    fillRectRgba(data.baseTex, 4, 4, kSize - 8, kSize - 8, {8, 12, 20, 148});
    strokeRectRgba(data.baseTex, 4, 4, kSize - 8, kSize - 8, 1, {115, 138, 170, 125});
    // Corner ticks
    const ColorRgba8 bracketCol{215, 228, 245, 220};
    fillRectRgba(data.baseTex, 4, 4, 16, 2, bracketCol);
    fillRectRgba(data.baseTex, 4, 4, 2, 16, bracketCol);
    fillRectRgba(data.baseTex, kSize - 20, 4, 16, 2, bracketCol);
    fillRectRgba(data.baseTex, kSize - 6, 4, 2, 16, bracketCol);
    fillRectRgba(data.baseTex, 4, kSize - 6, 16, 2, bracketCol);
    fillRectRgba(data.baseTex, 4, kSize - 20, 2, 16, bracketCol);
    fillRectRgba(data.baseTex, kSize - 20, kSize - 6, 16, 2, bracketCol);
    fillRectRgba(data.baseTex, kSize - 6, kSize - 20, 2, 16, bracketCol);

    if (!course.sectors.empty()) {
        float minX = 1e9f, maxX = -1e9f, minZ = 1e9f, maxZ = -1e9f;
        for (const auto& s : course.sectors) {
            minX = std::min(minX, s.center.x);
            maxX = std::max(maxX, s.center.x);
            minZ = std::min(minZ, s.center.z);
            maxZ = std::max(maxZ, s.center.z);
        }
        const float spanX = std::max(20.0f, maxX - minX);
        const float spanZ = std::max(20.0f, maxZ - minZ);
        const float availW = static_cast<float>(kSize - 44);
        const float availH = static_cast<float>(kSize - 58);
        const float scale = std::min(availW / spanX, availH / spanZ);
        const float drawW = spanX * scale;
        const float drawH = spanZ * scale;
        const float padX = (static_cast<float>(kSize) - drawW) * 0.5f;
        const float padY = 20.0f + (availH - drawH) * 0.5f;

        data.minX = minX;
        data.maxX = maxX;
        data.minZ = minZ;
        data.maxZ = maxZ;
        data.scale = scale;
        data.padX = padX;
        data.padY = padY;
        data.valid = true;

        auto toPx = [&](float wx, float wz) -> Vec2 {
            return {padX + (wx - minX) * scale, padY + (wz - minZ) * scale};
        };

        // Pass 1: dark outer road casing
        for (size_t i = 0; i < course.sectors.size(); ++i) {
            const auto& s = course.sectors[i];
            const size_t nextIdx = (s.nextIndex < course.sectors.size()) ? s.nextIndex : ((i + 1) % course.sectors.size());
            const Vec2 a = toPx(s.center.x, s.center.z);
            const Vec2 b = toPx(course.sectors[nextIdx].center.x, course.sectors[nextIdx].center.z);
            drawLineRgba(data.baseTex, a.x, a.y, b.x, b.y, 7.5f, {10, 14, 22, 225});
        }
        // Pass 2: crisp silver-white track ribbon
        for (size_t i = 0; i < course.sectors.size(); ++i) {
            const auto& s = course.sectors[i];
            const size_t nextIdx = (s.nextIndex < course.sectors.size()) ? s.nextIndex : ((i + 1) % course.sectors.size());
            const Vec2 a = toPx(s.center.x, s.center.z);
            const Vec2 b = toPx(course.sectors[nextIdx].center.x, course.sectors[nextIdx].center.z);
            drawLineRgba(data.baseTex, a.x, a.y, b.x, b.y, 3.5f, {218, 228, 244, 240});
        }

        // Start/Finish perpendicular gate at sector 0
        const auto& s0 = course.sectors[0];
        const Vec2 p0 = toPx(s0.center.x, s0.center.z);
        Vec2 nXZ{s0.normal.x, s0.normal.z};
        const float nLen = nXZ.length();
        Vec2 perp{1.0f, 0.0f};
        if (nLen > 1e-4f) {
            nXZ = nXZ * (1.0f / nLen);
            perp = {-nXZ.y, nXZ.x};
        }
        drawLineRgba(data.baseTex,
                     p0.x - perp.x * 8.0f, p0.y - perp.y * 8.0f,
                     p0.x + perp.x * 8.0f, p0.y + perp.y * 8.0f,
                     3.0f, {235, 52, 48, 255});
        fillRectRgba(data.baseTex, static_cast<int>(p0.x) - 1, static_cast<int>(p0.y) - 1, 3, 3, {255, 255, 255, 255});
    }

    const std::string label = course.summary.name.empty() ? std::string("COURSE MAP") : course.summary.name;
    drawTextRgba(data.baseTex, 12, kSize - 20, label, 1, {188, 212, 242, 230}, kSize - 24);
    return data;
}

RgbaTexture compositeTrackMinimapTexture(const MinimapBakeData& base,
                                         const std::vector<MinimapCarDot>& cars) {
    RgbaTexture tex = base.baseTex;
    if (!tex.valid()) {
        tex.width = 256;
        tex.height = 256;
        tex.rgba.assign(256u * 256u * 4u, 0);
    }

    if (base.valid) {
        auto toPx = [&](float wx, float wz) -> Vec2 {
            return {
                std::clamp(base.padX + (wx - base.minX) * base.scale, 10.0f, static_cast<float>(tex.width - 10)),
                std::clamp(base.padY + (wz - base.minZ) * base.scale, 10.0f, static_cast<float>(tex.height - 26))
            };
        };

        // Pass 1: AI opponent markers
        for (const auto& c : cars) {
            if (c.isPlayer) continue;
            const Vec2 p = toPx(c.posXZ.x, c.posXZ.y);
            const int ix = static_cast<int>(std::lround(p.x));
            const int iy = static_cast<int>(std::lround(p.y));
            drawCircleRgba(tex, ix, iy, 5, {10, 12, 18, 245});
            drawCircleRgba(tex, ix, iy, 3, {255, 148, 48, 255});
        }

        // Pass 2: Player directional arrow + glowing cyan halo on top
        for (const auto& c : cars) {
            if (!c.isPlayer) continue;
            const Vec2 p = toPx(c.posXZ.x, c.posXZ.y);
            const int ix = static_cast<int>(std::lround(p.x));
            const int iy = static_cast<int>(std::lround(p.y));
            // bodyPose.orientation.rotate({0,0,-1}) has XZ = (-sin(yaw), -cos(yaw))
            const float dx = -std::sin(c.yawRad);
            const float dy = -std::cos(c.yawRad);
            drawCircleRgba(tex, ix, iy, 7, {8, 12, 18, 250});
            drawCircleRgba(tex, ix, iy, 5, {56, 212, 255, 255});
            drawLineRgba(tex, p.x, p.y, p.x + dx * 10.0f, p.y + dy * 10.0f, 3.0f, {250, 252, 255, 255});
            drawCircleRgba(tex, ix, iy, 2, {255, 255, 255, 255});
        }
    }

    flipRgbaVertical(tex);
    return tex;
}

RgbaTexture buildDashTelemetryHudTexture(const CockpitTelemetry& telemetry) {
    RgbaTexture tex{};
    tex.width = 512;
    tex.height = 128;
    tex.rgba.assign(static_cast<size_t>(tex.width) * tex.height * 4, 0);

    // Slim holographic dash-top smoked glass strip
    fillRectRgba(tex, 4, 4, tex.width - 8, tex.height - 8, {8, 12, 20, 154});
    fillRectRgba(tex, 4, 4, tex.width - 8, 2, {165, 185, 215, 180});
    fillRectRgba(tex, 4, tex.height - 6, tex.width - 8, 2, {75, 115, 165, 155});

    // Left: Gear Indicator Pill
    fillRectRgba(tex, 14, 14, 80, 100, {14, 20, 32, 210});
    strokeRectRgba(tex, 14, 14, 80, 100, 1, {115, 155, 205, 200});
    char gearBuf[8];
    if (telemetry.gear <= 0) {
        std::snprintf(gearBuf, sizeof(gearBuf), "R");
    } else {
        std::snprintf(gearBuf, sizeof(gearBuf), "%d", std::clamp(static_cast<int>(telemetry.gear), 1, 9));
    }
    const bool atRedline = (telemetry.rpm >= telemetry.redlineRpm * 0.96f);
    const ColorRgba8 gearCol = atRedline ? ColorRgba8{255, 68, 52, 255} : ColorRgba8{255, 206, 68, 255};
    drawTextRgba(tex, 36, 30, gearBuf, 7, gearCol);
    drawTextRgba(tex, 34, 92, "GEAR", 1, {145, 180, 220, 230});

    // Center: Segmented GT1 RPM Tach Bar + Throttle / Brake bars
    const float maxRpm = std::max(4000.0f, telemetry.maxRpm);
    const float rpmFrac = std::clamp(telemetry.rpm / maxRpm, 0.0f, 1.0f);
    const float redFrac = std::clamp(telemetry.redlineRpm / maxRpm, 0.55f, 0.96f);

    constexpr int kSegs = 18;
    const int rpmX = 110;
    const int rpmY = 18;
    const int segW = 10;
    const int segGap = 3;
    const int segH = 34;
    const int litSegs = static_cast<int>(std::lround(rpmFrac * static_cast<float>(kSegs)));
    for (int s = 0; s < kSegs; ++s) {
        const float sf = (static_cast<float>(s) + 0.5f) / static_cast<float>(kSegs);
        const int bx = rpmX + s * (segW + segGap);
        ColorRgba8 offCol{24, 30, 42, 200};
        ColorRgba8 onCol{65, 170, 248, 255};
        if (sf >= redFrac) {
            offCol = {46, 18, 20, 205};
            onCol = {245, 55, 48, 255};
        } else if (sf >= redFrac - 0.14f) {
            onCol = {255, 188, 52, 255};
        } else if (sf >= 0.42f) {
            onCol = {72, 235, 155, 255};
        }
        fillRectRgba(tex, bx, rpmY, segW, segH, (s < litSegs) ? onCol : offCol);
    }

    char rpmBuf[24];
    std::snprintf(rpmBuf, sizeof(rpmBuf), "%4d RPM", std::max(0, static_cast<int>(std::lround(telemetry.rpm))));
    drawTextRgba(tex, 110, 60, rpmBuf, 2, {218, 232, 248, 245});

    // Slim GAS + BRK bars
    auto drawPedalBar = [&](int bx, int by, int bw, const char* tag, float val, const ColorRgba8& fillCol) {
        drawTextRgba(tex, bx, by + 2, tag, 1, {180, 198, 222, 235});
        const int barX = bx + 28;
        const int barW = bw - 28;
        fillRectRgba(tex, barX, by, barW, 12, {18, 24, 34, 210});
        strokeRectRgba(tex, barX, by, barW, 12, 1, {75, 92, 118, 180});
        const int wFill = static_cast<int>(std::clamp(val, 0.0f, 1.0f) * static_cast<float>(barW - 4));
        if (wFill > 0) {
            fillRectRgba(tex, barX + 2, by + 2, wFill, 8, fillCol);
        }
    };
    drawPedalBar(110, 84, 232, "GAS", telemetry.throttle, {68, 235, 132, 255});
    drawPedalBar(110, 102, 232, "BRK", telemetry.brake, {242, 68, 62, 255});

    // Right: Large Speed + Unit
    const float spd = telemetry.useMph ? telemetry.speedMph : telemetry.speedKmh;
    char spdBuf[16];
    std::snprintf(spdBuf, sizeof(spdBuf), "%3d", std::max(0, static_cast<int>(std::lround(spd))));
    drawTextRgba(tex, 362, 26, spdBuf, 6, {245, 249, 255, 255});
    drawTextRgba(tex, 424, 86, telemetry.useMph ? "MPH" : "KM/H", 2, {125, 196, 255, 245});

    flipRgbaVertical(tex);
    return tex;
}

Mat4 makePerspectiveMatrix(float fovYRad, float aspect, float nearZ, float farZ) {
    const float halfTan = std::tan(fovYRad * 0.5f);
    const float safeAspect = std::max(aspect, 0.1f);
    Mat4 out{};
    out.m.fill(0.0f);
    out.m[0] = 1.0f / (safeAspect * halfTan);
    out.m[5] = 1.0f / halfTan;
    out.m[10] = -(farZ + nearZ) / (farZ - nearZ);
    out.m[11] = -1.0f;
    out.m[14] = -(2.0f * farZ * nearZ) / (farZ - nearZ);
    return out;
}

Mat4 makeViewMatrixFromPose(const Pose& worldPose) {
    return Mat4::fromPose(worldPose.inverse());
}

Mat4 makeTranslateMatrix(const Vec3& t) {
    Mat4 out = Mat4::identity();
    out.m[12] = t.x;
    out.m[13] = t.y;
    out.m[14] = t.z;
    return out;
}

Mat4 makeRotateAxisAngleMatrix(const Vec3& axis, float radians) {
    return Mat4::fromPose(Pose{Quat::fromAxisAngle(axis, radians), {}});
}

}  // namespace render_internal

}  // namespace turismo
