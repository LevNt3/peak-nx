#pragma once

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>
#include <deko3d.h>
#include "pkui_format.h"

namespace ui {

constexpr uint32_t kMaxQuads = 6144;
constexpr uint32_t kSlotWhite = 0;
constexpr uint32_t kSlotFontSdf = 1;
constexpr uint32_t kSlotSpriteBase = 2; // slots 2..63 (up to 62 Unity UI sprites)

struct UiVertex {
    float x, y;
    float u, v;
    float r, g, b, a;
    float mode; // 0.0 = normal texture, 1.0 = DarumaDropOne SDF font
};
static_assert(sizeof(UiVertex) == 36);

struct UiBatch {
    DkResHandle tex;
    uint32_t firstVert;
    uint32_t vertCount;
    uint8_t stencilMode; // 0 = none, 1 = write mask (ref=1), 2 = test stencil == 1
};

struct UiPageRenderState {
    uint32_t selectedGroup = 0;
    uint32_t disabledGroupMask = 0; // bit (1 << groupId) dimmed
    const char* versionStr = "v3.2.0";
    const char* timerStr = nullptr;
    const char* devMsgStr = nullptr;
    const char* bpPlayerName = "SWITCH SCOUT";
    const char* bpAscentTitle = nullptr;
    const char* bpAscentDesc = nullptr;
    float preAlphaUnity = 0.0f;
    float preAlphaLandfall = 0.0f;
    float preAlphaAggro = 0.0f;
    float preAlphaCombined = 0.0f;
    float preAlphaStar = 0.0f;
    float staminaFrac = 1.0f;
};

struct UiRenderer {
    DkResHandle whiteTex = 0;
    DkResHandle sdfFontTex = 0;
    bool loadedPack = false;

    pkui::Header hdr{};
    pkui::Glyph glyphs[95] = {};
    std::vector<pkui::Sprite> sprites;
    std::vector<DkResHandle> spriteHandles;
    std::vector<pkui::Page> pages;
    std::vector<pkui::Node> nodes;
    std::vector<char> strBlob;

    std::vector<UiVertex> verts;
    std::vector<UiBatch> batches;
    uint8_t curStencilMode = 0;

    void begin() {
        verts.clear();
        batches.clear();
        curStencilMode = 0;
    }

    const char* getNodeStr(uint32_t off) const {
        if (off >= strBlob.size()) return "";
        return &strBlob[off];
    }

    void pushQuadPts(DkResHandle tex, float mode,
                     float x0, float y0, float x1, float y1,
                     float x2, float y2, float x3, float y3,
                     float u0, float v0, float u1, float v1,
                     float r, float g, float b, float a) {
        if (verts.size() + 6 > kMaxQuads * 6 || a <= 0.002f) return;
        uint32_t first = static_cast<uint32_t>(verts.size());
        verts.push_back({x0, y0, u0, v0, r, g, b, a, mode});
        verts.push_back({x1, y1, u1, v0, r, g, b, a, mode});
        verts.push_back({x2, y2, u1, v1, r, g, b, a, mode});
        verts.push_back({x0, y0, u0, v0, r, g, b, a, mode});
        verts.push_back({x2, y2, u1, v1, r, g, b, a, mode});
        verts.push_back({x3, y3, u0, v1, r, g, b, a, mode});
        if (!batches.empty() && batches.back().tex == tex && batches.back().stencilMode == curStencilMode) {
            batches.back().vertCount += 6;
        } else {
            batches.push_back({tex, first, 6, curStencilMode});
        }
    }

    void pushAffineSubRect(DkResHandle tex, float mode,
                           const float o[2], const float ax[2], const float ay[2],
                           float rx0, float ry0, float rx1, float ry1,
                           float u0, float v0, float u1, float v1,
                           float r, float g, float b, float a) {
        float x0 = o[0] + ax[0] * rx0 + ay[0] * ry0;
        float y0 = o[1] + ax[1] * rx0 + ay[1] * ry0;
        float x1 = o[0] + ax[0] * rx1 + ay[0] * ry0;
        float y1 = o[1] + ax[1] * rx1 + ay[1] * ry0;
        float x2 = o[0] + ax[0] * rx1 + ay[0] * ry1;
        float y2 = o[1] + ax[1] * rx1 + ay[1] * ry1;
        float x3 = o[0] + ax[0] * rx0 + ay[0] * ry1;
        float y3 = o[1] + ax[1] * rx0 + ay[1] * ry1;
        pushQuadPts(tex, mode, x0, y0, x1, y1, x2, y2, x3, y3, u0, v0, u1, v1, r, g, b, a);
    }

    void drawRect(float x, float y, float w, float h, float r, float g, float b, float a) {
        float o[2] = {x, y}, ax[2] = {w, 0}, ay[2] = {0, h};
        pushAffineSubRect(whiteTex, 0.0f, o, ax, ay, 0, 0, 1, 1, 0, 0, 1, 1, r, g, b, a);
    }

    void drawSpriteSliced(int32_t spriteId, const float o[2], const float ax[2], const float ay[2],
                          float ppuMul, float mode, float r, float g, float b, float a) {
        if (spriteId < 0 || static_cast<size_t>(spriteId) >= sprites.size()) {
            pushAffineSubRect(whiteTex, 0.0f, o, ax, ay, 0, 0, 1, 1, 0, 0, 1, 1, r, g, b, a);
            return;
        }
        const auto& sp = sprites[spriteId];
        DkResHandle tex = spriteHandles[spriteId];
        float w = std::hypot(ax[0], ax[1]);
        float h = std::hypot(ay[0], ay[1]);
        if (w < 0.5f || h < 0.5f) return;

        // Unity 9-slice border pixels converted to screen pixels using ppu/ppuMul
        float scale = (100.0f / std::max(sp.ppu, 1.0f)) / std::max(ppuMul, 0.01f);
        float bL = sp.border[0] * scale;
        float bB = sp.border[1] * scale;
        float bR = sp.border[2] * scale;
        float bT = sp.border[3] * scale;

        if (bL + bR <= 0.5f && bT + bB <= 0.5f) {
            pushAffineSubRect(tex, mode, o, ax, ay, 0, 0, 1, 1, 0, 0, 1, 1, r, g, b, a);
            return;
        }
        // Clamp borders proportionally if rect is smaller than border sum (exact Unity behavior)
        if (bL + bR > w && (bL + bR) > 0.0f) {
            float k = w / (bL + bR);
            bL *= k; bR *= k;
        }
        if (bT + bB > h && (bT + bB) > 0.0f) {
            float k = h / (bT + bB);
            bT *= k; bB *= k;
        }

        float xs[4] = { 0.0f, bL / w, 1.0f - bR / w, 1.0f };
        float ys[4] = { 0.0f, bT / h, 1.0f - bB / h, 1.0f };
        float us[4] = { 0.0f, sp.border[0] / sp.tex_w, 1.0f - sp.border[2] / sp.tex_w, 1.0f };
        float vs[4] = { 0.0f, sp.border[3] / sp.tex_h, 1.0f - sp.border[1] / sp.tex_h, 1.0f };

        for (int row = 0; row < 3; ++row) {
            if (ys[row + 1] - ys[row] < 1e-4f) continue;
            for (int col = 0; col < 3; ++col) {
                if (xs[col + 1] - xs[col] < 1e-4f) continue;
                pushAffineSubRect(tex, mode, o, ax, ay,
                                  xs[col], ys[row], xs[col + 1], ys[row + 1],
                                  us[col], vs[row], us[col + 1], vs[row + 1],
                                  r, g, b, a);
            }
        }
    }

    float measureSdfLine(const char* s, size_t len, float fontPx) const {
        if (!loadedPack || !s) return static_cast<float>(len) * fontPx * 0.5f;
        float w = 0.0f;
        for (size_t i = 0; i < len; ++i) {
            unsigned char ch = static_cast<unsigned char>(s[i]);
            if (ch < 32 || ch > 126) ch = '?';
            w += glyphs[ch - 32].adv * fontPx;
        }
        return w;
    }

    // Draw DarumaDropOne SDF text inside an arbitrary rotated Unity RectTransform
    void drawSdfTextInRect(const char* text, float fontPx, uint32_t align, bool wordWrap,
                           const float o[2], const float ax[2], const float ay[2],
                           float r, float g, float b, float a) {
        if (!loadedPack || !sdfFontTex || !text || !*text || a <= 0.002f) return;
        float rectW = std::hypot(ax[0], ax[1]);
        float rectH = std::hypot(ay[0], ay[1]);
        if (rectW < 1.0f) rectW = 600.0f;
        if (rectH < 1.0f) rectH = fontPx * 1.4f;

        // Unit basis vectors along Unity local +X and +Y (downward)
        float ux[2] = { ax[0] / std::max(std::hypot(ax[0], ax[1]), 1e-4f),
                        ax[1] / std::max(std::hypot(ax[0], ax[1]), 1e-4f) };
        float uy[2] = { ay[0] / std::max(std::hypot(ay[0], ay[1]), 1e-4f),
                        ay[1] / std::max(std::hypot(ay[0], ay[1]), 1e-4f) };
        if (std::hypot(ay[0], ay[1]) < 1e-3f) {
            uy[0] = -ux[1]; uy[1] = ux[0];
        }

        // Split into wrapped lines
        std::vector<std::string> lines;
        const char* p = text;
        while (*p) {
            const char* nl = std::strchr(p, '\n');
            std::string para = nl ? std::string(p, static_cast<size_t>(nl - p)) : std::string(p);
            if (!wordWrap || measureSdfLine(para.c_str(), para.size(), fontPx) <= rectW + 2.0f) {
                lines.push_back(para);
            } else {
                size_t start = 0;
                while (start < para.size()) {
                    size_t best = start;
                    size_t i = start;
                    while (i < para.size()) {
                        while (i < para.size() && para[i] == ' ') ++i;
                        size_t wend = i;
                        while (wend < para.size() && para[wend] != ' ') ++wend;
                        if (measureSdfLine(para.c_str() + start, wend - start, fontPx) <= rectW + 2.0f || best == start) {
                            best = wend;
                            i = wend;
                        } else {
                            break;
                        }
                    }
                    if (best <= start) best = std::min(para.size(), start + 1);
                    lines.push_back(para.substr(start, best - start));
                    start = best;
                    while (start < para.size() && para[start] == ' ') ++start;
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
        if (lines.empty()) return;

        float lineH = fontPx * std::max(hdr.font_line_height, 1.05f);
        float totalH = lineH * static_cast<float>(lines.size());
        float startY = std::max(0.0f, (rectH - totalH) * 0.5f) + fontPx * std::min(hdr.font_ascent, 0.92f);

        for (size_t li = 0; li < lines.size(); ++li) {
            const auto& line = lines[li];
            float lw = measureSdfLine(line.c_str(), line.size(), fontPx);
            float startX = 0.0f;
            if (align == 2 || align == 0) startX = (rectW - lw) * 0.5f;      // Center
            else if (align == 4)          startX = rectW - lw;               // Right

            float cx = startX;
            float baseY = startY + static_cast<float>(li) * lineH;
            for (char c : line) {
                unsigned char ch = static_cast<unsigned char>(c);
                if (ch < 32 || ch > 126) ch = '?';
                const auto& gl = glyphs[ch - 32];
                if (gl.w > 0.0f && gl.h > 0.0f) {
                    float gx = cx + gl.bx * fontPx;
                    float gy = baseY - gl.by * fontPx;
                    float gw = gl.w * fontPx;
                    float gh = gl.h * fontPx;
                    float go[2] = { o[0] + ux[0] * gx + uy[0] * gy,
                                    o[1] + ux[1] * gx + uy[1] * gy };
                    float gax[2] = { ux[0] * gw, ux[1] * gw };
                    float gay[2] = { uy[0] * gh, uy[1] * gh };
                    pushAffineSubRect(sdfFontTex, 1.0f, go, gax, gay,
                                      0, 0, 1, 1, gl.u0, gl.v0, gl.u1, gl.v1,
                                      r, g, b, a);
                }
                cx += gl.adv * fontPx;
            }
        }
    }

    // Simple helper for dynamic HUD/Settings rows using PEAK's real DarumaDropOne SDF font
    void drawTextSimple(float x, float y, float w, float h, float fontPx, uint32_t align,
                        const char* text, float r, float g, float b, float a) {
        float o[2] = {x, y}, ax[2] = {w, 0}, ay[2] = {0, h};
        drawSdfTextInRect(text, fontPx, align, false, o, ax, ay, r, g, b, a);
    }

    int32_t findHudSpriteByTag(uint32_t tag) const {
        if (!loadedPack || pkui::kPageStaminaHud >= pages.size()) return -1;
        const auto& pg = pages[pkui::kPageStaminaHud];
        for (uint32_t i = 0; i < pg.node_count; ++i) {
            const auto& n = nodes[pg.first_node + i];
            if (n.tag == tag) return n.sprite_id;
        }
        return -1;
    }

    void drawIconByTag(uint32_t tag, float x, float y, float w, float h,
                       float r = 1.0f, float g = 1.0f, float b = 1.0f, float a = 1.0f) {
        int32_t sid = findHudSpriteByTag(tag);
        if (sid < 0 || static_cast<size_t>(sid) >= spriteHandles.size()) return;
        float o[2] = {x, y}, ax[2] = {w, 0}, ay[2] = {0, h};
        pushAffineSubRect(spriteHandles[sid], 0.0f, o, ax, ay, 0, 0, 1, 1, 0, 0, 1, 1, r, g, b, a);
    }

    void drawOutlineByTag(uint32_t tag, float x, float y, float w, float h, float ppuMul,
                          float r, float g, float b, float a) {
        int32_t sid = findHudSpriteByTag(tag);
        if (sid < 0 || static_cast<size_t>(sid) >= spriteHandles.size()) return;
        float o[2] = {x, y}, ax[2] = {w, 0}, ay[2] = {0, h};
        drawSpriteSliced(sid, o, ax, ay, ppuMul, 2.0f, r, g, b, a);
    }

    void renderUnityPage(uint32_t pageId, const UiPageRenderState& st) {
        if (!loadedPack || pageId >= pages.size()) return;
        const auto& pg = pages[pageId];
        for (uint32_t i = 0; i < pg.node_count; ++i) {
            const auto& n = nodes[pg.first_node + i];
            float r = n.color[0], g = n.color[1], b = n.color[2], a = n.color[3];
            float o[2] = {n.origin[0], n.origin[1]};
            float ax[2] = {n.axis_x[0], n.axis_x[1]};
            float ay[2] = {n.axis_y[0], n.axis_y[1]};

            // Pretitle animation alpha overrides
            if (pageId == pkui::kPagePretitle) {
                if (n.tag == pkui::kTagPreUnity)         a *= st.preAlphaUnity;
                else if (n.tag == pkui::kTagPreLandfall) a *= st.preAlphaLandfall;
                else if (n.tag == pkui::kTagPreAggro)    a *= st.preAlphaAggro;
                else if (n.tag == pkui::kTagPreCombined) { r = 0.96f; g = 0.95f; b = 0.90f; a = st.preAlphaCombined; }
                else if (n.tag == pkui::kTagPreStar)     a = st.preAlphaStar;
                else if (n.tag == pkui::kTagPreDap)      a = 0.0f;
            }

            // Hide solo extra scout icons on Boarding Pass
            if (n.tag == pkui::kTagBpScout2 || n.tag == pkui::kTagBpScout3 || n.tag == pkui::kTagBpScout4) {
                continue;
            }

            // Interactive group highlight / disabled tint
            if (n.group_id != pkui::kGroupNone) {
                bool isSel = (n.group_id == st.selectedGroup);
                bool isDis = ((st.disabledGroupMask & (1u << n.group_id)) != 0);
                if (isDis && n.kind == pkui::kKindImage) {
                    r *= 0.55f; g *= 0.55f; b *= 0.55f; a *= 0.70f;
                }
                if (isSel) {
                    // Avoid per-child center scaling on compound BoardingPass START button so children stay aligned
                    if (n.group_id != pkui::kGroupBpStart) {
                        float cx = o[0] + (ax[0] + ay[0]) * 0.5f;
                        float cy = o[1] + (ax[1] + ay[1]) * 0.5f;
                        ax[0] *= 1.055f; ax[1] *= 1.055f;
                        ay[0] *= 1.055f; ay[1] *= 1.055f;
                        o[0] = cx - (ax[0] + ay[0]) * 0.5f;
                        o[1] = cy - (ax[1] + ay[1]) * 0.5f;
                    }
                    if (n.kind == pkui::kKindImage && (r + g + b) > 0.25f) {
                        r = std::min(1.0f, r * 1.16f);
                        g = std::min(1.0f, g * 1.16f);
                        b = std::min(1.0f, b * 1.10f);
                    }
                }
            }

            if (a <= 0.003f) continue;

            if (n.flags & pkui::kFlagMaskWrite)      curStencilMode = 1;
            else if (n.flags & pkui::kFlagMaskTest)  curStencilMode = 2;
            else                                     curStencilMode = 0;

            if (n.kind == pkui::kKindImage) {
                if ((n.flags & pkui::kFlagPreserveAspect) && n.sprite_id >= 0 && static_cast<size_t>(n.sprite_id) < sprites.size()) {
                    const auto& sp = sprites[n.sprite_id];
                    float rw = std::hypot(ax[0], ax[1]);
                    float rh = std::hypot(ay[0], ay[1]);
                    float spAsp = static_cast<float>(sp.tex_w) / std::max(1.0f, static_cast<float>(sp.tex_h));
                    float rAsp = rw / std::max(1.0f, rh);
                    if (spAsp > rAsp) {
                        float nh = rw / spAsp;
                        float dy = (rh - nh) * 0.5f / rh;
                        o[0] += ay[0] * dy; o[1] += ay[1] * dy;
                        ay[0] *= (nh / rh); ay[1] *= (nh / rh);
                    } else {
                        float nw = rh * spAsp;
                        float dx = (rw - nw) * 0.5f / rw;
                        o[0] += ax[0] * dx; o[1] += ax[1] * dx;
                        ax[0] *= (nw / rw); ax[1] *= (nw / rw);
                    }
                }

                float imgMode = (n.flags & pkui::kFlagSdfCutout) ? 2.0f : 0.0f;
                if (n.img_type == 1) {
                    drawSpriteSliced(n.sprite_id, o, ax, ay, n.ppu_mul, imgMode, r, g, b, a);
                } else if (n.img_type == 2 && n.sprite_id >= 0 && static_cast<size_t>(n.sprite_id) < sprites.size()) {
                    // Tiled sprite (e.g., DottedLine on BoardingPass)
                    float w = std::hypot(ax[0], ax[1]);
                    float h = std::hypot(ay[0], ay[1]);
                    float tileU = std::max(1.0f, w / std::max(h, 8.0f));
                    pushAffineSubRect(spriteHandles[n.sprite_id], imgMode, o, ax, ay,
                                      0, 0, 1, 1, 0, 0, tileU, 1, r, g, b, a);
                } else {
                    DkResHandle tex = (n.sprite_id >= 0 && static_cast<size_t>(n.sprite_id) < spriteHandles.size())
                                    ? spriteHandles[n.sprite_id] : whiteTex;
                    pushAffineSubRect(tex, imgMode, o, ax, ay, 0, 0, 1, 1, 0, 0, 1, 1, r, g, b, a);
                }
            } else if (n.kind == pkui::kKindText) {
                const char* txt = getNodeStr(n.str_off);
                if (n.tag == pkui::kTagTitleVersion && st.versionStr) txt = st.versionStr;
                else if (n.tag == pkui::kTagTitleTimer && st.timerStr) txt = st.timerStr;
                else if (n.tag == pkui::kTagTitleDevMessage && st.devMsgStr) txt = st.devMsgStr;
                else if (n.tag == pkui::kTagBpAscentTitle && st.bpAscentTitle) txt = st.bpAscentTitle;
                else if (n.tag == pkui::kTagBpAscentDesc && st.bpAscentDesc) txt = st.bpAscentDesc;
                else if (n.tag == pkui::kTagBpRewardGroup && st.bpPlayerName) txt = st.bpPlayerName;
                drawSdfTextInRect(txt, n.font_size, n.align, (n.flags & pkui::kFlagWordWrap) != 0,
                                  o, ax, ay, r, g, b, a);
            }
        }
        curStencilMode = 0;
    }
};

} // namespace ui
