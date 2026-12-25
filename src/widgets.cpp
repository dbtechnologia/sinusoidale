// Sinusoïdale — widgets personalizados (botões giratórios, faders, medidores)
#include <cmath>
#include <cstdio>
#include <cstring>
#include "app.h"
#include "imgui_internal.h"

namespace sn {
namespace ui {

static float toNorm(float v, float mn, float mx, bool lg) {
    if (lg && mn > 0) return (std::log(v) - std::log(mn)) / (std::log(mx) - std::log(mn));
    return (v - mn) / (mx - mn);
}
static float fromNorm(float t, float mn, float mx, bool lg) {
    t = clampv(t, 0.f, 1.f);
    if (lg && mn > 0) return std::exp(std::log(mn) + t * (std::log(mx) - std::log(mn)));
    return mn + t * (mx - mn);
}

// formata o valor; um formato terminado em " s" mostra milissegundos abaixo de 1 segundo
static void knobText(char* buf, size_t n, const char* fmt, float v) {
    size_t L = std::strlen(fmt);
    if (L >= 2 && fmt[L - 1] == 's' && fmt[L - 2] == ' ' && std::fabs(v) < 1.f) {
        if (std::fabs(v) < 0.01f) snprintf(buf, n, "%.1f ms", v * 1000.f);
        else snprintf(buf, n, "%.0f ms", v * 1000.f);
        return;
    }
    snprintf(buf, n, fmt, v);
}

bool Knob(const char* id, float* v, float mn, float mx, float def, const char* fmt, bool lg, float size, const char* label) {
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushID(id);
    ImGui::BeginGroup();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float labelW = label ? std::max(size, ImGui::CalcTextSize(label).x) : size;
    float off = (labelW - size) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(p.x + off, p.y));
    ImGui::InvisibleButton("##k", ImVec2(size, size));
    bool changed = false;
    bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
    float t = toNorm(*v, mn, mx, lg);
    if (active && io.MouseDelta.y != 0) {
        float speed = io.KeyShift ? 0.001f : 0.005f;
        t = clampv(t - io.MouseDelta.y * speed, 0.f, 1.f);
        *v = fromNorm(t, mn, mx, lg);
        changed = true;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(0)) { *v = def; changed = true; t = toNorm(*v, mn, mx, lg); }
    if (hovered && io.MouseWheel != 0 && !active) {
        t = clampv(t + io.MouseWheel * 0.02f, 0.f, 1.f);
        *v = fromNorm(t, mn, mx, lg);
        changed = true;
        ImGui::MarkItemEdited(ImGui::GetItemID());
    }
    ImVec2 c(p.x + off + size * 0.5f, p.y + size * 0.5f);
    float r = size * 0.42f;
    float a0 = (float)(PI * 0.75), a1 = (float)(PI * 2.25);
    float a = a0 + (a1 - a0) * t;
    dl->AddCircleFilled(c, r, IM_COL32(28, 33, 42, 255), 32);
    dl->PathArcTo(c, r - 1, a0, a1, 32);
    dl->PathStroke(IM_COL32(60, 68, 82, 255), 0, 3.f);
    float az = mn < 0 && mx > 0 ? a0 + (a1 - a0) * toNorm(0, mn, mx, lg) : a0;
    dl->PathArcTo(c, r - 1, std::min(az, a), std::max(az, a), 32);
    dl->PathStroke(active || hovered ? IM_COL32(255, 196, 92, 255) : IM_COL32(64, 200, 190, 255), 0, 3.f);
    dl->AddLine(c, ImVec2(c.x + std::cos(a) * (r - 4), c.y + std::sin(a) * (r - 4)), IM_COL32(230, 235, 240, 255), 2.f);
    if (active || hovered) {
        char buf[64];
        knobText(buf, sizeof buf, fmt, *v);
        ImGui::SetTooltip("%s%s%s", label ? label : "", label ? ": " : "", buf);
    }
    if (label) {
        ImVec2 ts = ImGui::CalcTextSize(label);
        ImGui::SetCursorScreenPos(ImVec2(p.x + (labelW - ts.x) * 0.5f, p.y + size + 1));
        ImGui::TextUnformatted(label);
        char buf[48];
        knobText(buf, sizeof buf, fmt, *v);
        ImVec2 vs = ImGui::CalcTextSize(buf);
        ImGui::SetCursorScreenPos(ImVec2(p.x + (labelW - vs.x) * 0.5f, ImGui::GetCursorScreenPos().y));
        ImGui::TextDisabled("%s", buf);
    }
    ImGui::EndGroup();
    ImGui::PopID();
    return changed;
}

bool Fader(const char* id, float* db, float h, float w) {
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushID(id);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##f", ImVec2(w, h));
    bool changed = false;
    // mapeamento: -60..+6 dB, com mais resolução perto de 0 dB
    auto toY = [&](float d) {
        float t = d <= -60 ? 0.f : std::pow((d + 60.f) / 66.f, 2.0f);
        return p.y + h - 6 - t * (h - 12);
    };
    auto fromY = [&](float y) {
        float t = clampv((p.y + h - 6 - y) / (h - 12), 0.f, 1.f);
        return std::sqrt(t) * 66.f - 60.f;
    };
    if (ImGui::IsItemActive()) {
        if (io.KeyShift) *db = clampv(*db - io.MouseDelta.y * 0.05f, -60.f, 6.f);
        else if (io.MouseDelta.y != 0) *db = clampv(fromY(toY(*db) + io.MouseDelta.y), -60.f, 6.f);
        changed = io.MouseDelta.y != 0;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) { *db = 0; changed = true; }
    if (ImGui::IsItemHovered() && io.MouseWheel != 0) {
        *db = clampv(*db + io.MouseWheel * 0.5f, -60.f, 6.f);
        changed = true;
        ImGui::MarkItemEdited(ImGui::GetItemID());
    }
    float cx = p.x + w * 0.5f;
    dl->AddRectFilled(ImVec2(cx - 2, p.y + 4), ImVec2(cx + 2, p.y + h - 4), IM_COL32(18, 20, 26, 255), 2);
    for (float mark : {6.f, 0.f, -6.f, -12.f, -24.f, -48.f}) {
        float y = toY(mark);
        dl->AddLine(ImVec2(p.x, y), ImVec2(p.x + 4, y), IM_COL32(110, 115, 125, 255));
    }
    float y = toY(*db);
    ImU32 cap = ImGui::IsItemActive() ? IM_COL32(255, 196, 92, 255) : IM_COL32(200, 205, 212, 255);
    dl->AddRectFilled(ImVec2(p.x + 1, y - 7), ImVec2(p.x + w - 1, y + 7), IM_COL32(48, 53, 63, 255), 3);
    dl->AddRect(ImVec2(p.x + 1, y - 7), ImVec2(p.x + w - 1, y + 7), cap, 3);
    dl->AddLine(ImVec2(p.x + 3, y), ImVec2(p.x + w - 3, y), cap, 2);
    if (ImGui::IsItemActive() || ImGui::IsItemHovered()) ImGui::SetTooltip("%.1f dB", *db);
    ImGui::PopID();
    return changed;
}

void Meter(float pl, float pr, float h, float w) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(w, h));
    float bw = (w - 1) * 0.5f;
    float vals[2] = {pl, pr};
    for (int c = 0; c < 2; ++c) {
        float x0 = p.x + c * (bw + 1), x1 = x0 + bw;
        dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x1, p.y + h), IM_COL32(16, 18, 22, 255));
        float db = linToDb(vals[c]);
        float t = clampv((db + 60.f) / 66.f, 0.f, 1.f);
        float top = p.y + h - t * h;
        float y0dB = p.y + h - (60.f / 66.f) * h, y6 = p.y + h - (54.f / 66.f) * h;
        dl->AddRectFilledMultiColor(ImVec2(x0, std::max(top, y6)), ImVec2(x1, p.y + h),
                                    IM_COL32(60, 200, 150, 255), IM_COL32(60, 200, 150, 255),
                                    IM_COL32(40, 150, 120, 255), IM_COL32(40, 150, 120, 255));
        if (top < y6) dl->AddRectFilled(ImVec2(x0, std::max(top, y0dB)), ImVec2(x1, y6), IM_COL32(240, 200, 70, 255));
        if (top < y0dB) dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, y0dB), IM_COL32(235, 70, 60, 255));
    }
}

bool ToggleButton(const char* label, bool* v, ImU32 onColor, ImVec2 size) {
    bool on = *v;
    if (on) {
        ImGui::PushStyleColor(ImGuiCol_Button, onColor);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, onColor);
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(15, 15, 18, 255));
    }
    bool pressed = ImGui::Button(label, size);
    if (on) ImGui::PopStyleColor(3);
    if (pressed) *v = !*v;
    return pressed;
}

bool ZoomScrollbar(const char* id, float* scroll, float* zoom, double content, float viewPx, ImVec2 size, bool horizontal,
                   float minZoom, float maxZoom) {
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushID(id);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##zsb", size);
    float trackLen = horizontal ? size.x : size.y;
    double total = std::max(1.0, content * (*zoom));
    float frac = (float)std::min(1.0, viewPx / total);
    float thumbLen = std::max(18.f, frac * trackLen);
    float maxScroll = (float)std::max(0.0, total - viewPx);
    *scroll = clampv(*scroll, 0.f, maxScroll);
    float t0 = maxScroll > 0 ? (*scroll / maxScroll) * (trackLen - thumbLen) : 0.f;
    float t1 = t0 + thumbLen;
    float mouse = horizontal ? io.MousePos.x - p.x : io.MousePos.y - p.y;
    static int mode = 0;   // 1 meio, 2 início, 3 fim
    static float grabOff = 0, startT0 = 0, startT1 = 0;
    bool changed = false;
    const float edge = 7.f;
    bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemActivated()) {
        startT0 = t0; startT1 = t1;
        if (mouse >= t0 && mouse <= t0 + edge) mode = 2;
        else if (mouse >= t1 - edge && mouse <= t1) mode = 3;
        else if (mouse > t0 && mouse < t1) { mode = 1; grabOff = mouse - t0; }
        else {   // clique fora: pula uma página
            *scroll = clampv(*scroll + (mouse < t0 ? -viewPx : viewPx) * 0.9f, 0.f, maxScroll);
            mode = 0;
            changed = true;
        }
    }
    if (ImGui::IsItemActive() && mode) {
        if (mode == 1 && trackLen > thumbLen) {
            float nt0 = clampv(mouse - grabOff, 0.f, trackLen - thumbLen);
            *scroll = nt0 / (trackLen - thumbLen) * maxScroll;
            changed = true;
        } else if (mode == 2 || mode == 3) {
            float a = mode == 2 ? clampv(mouse, 0.f, startT1 - 18.f) : startT0;
            float b = mode == 3 ? clampv(mouse, startT0 + 18.f, trackLen) : startT1;
            // a fração visível define o novo zoom; a ponta oposta fica parada
            float nf = (b - a) / trackLen;
            float nz = clampv((float)(viewPx / std::max(1e-6, nf * content)), minZoom, maxZoom);
            double ntotal = std::max(1.0, content * nz);
            float startUnits = (float)(a / trackLen * content);
            *zoom = nz;
            *scroll = clampv((float)(startUnits * nz), 0.f, (float)std::max(0.0, ntotal - viewPx));
            changed = true;
        }
    }
    if (ImGui::IsItemDeactivated()) mode = 0;
    bool overEdge = hov && ((mouse >= t0 && mouse <= t0 + edge) || (mouse >= t1 - edge && mouse <= t1));
    if (overEdge || (ImGui::IsItemActive() && mode >= 2)) ImGui::SetMouseCursor(horizontal ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), IM_COL32(20, 23, 29, 255), 4);
    ImVec2 a = horizontal ? ImVec2(p.x + t0, p.y + 2) : ImVec2(p.x + 2, p.y + t0);
    ImVec2 b = horizontal ? ImVec2(p.x + t1, p.y + size.y - 2) : ImVec2(p.x + size.x - 2, p.y + t1);
    ImU32 tc = ImGui::IsItemActive() ? IM_COL32(110, 124, 146, 255) : (hov ? IM_COL32(88, 100, 120, 255) : IM_COL32(64, 72, 88, 255));
    dl->AddRectFilled(a, b, tc, 4);
    // alças de zoom nas pontas
    ImU32 hc = IM_COL32(255, 196, 92, overEdge ? 255 : 150);
    if (horizontal) {
        dl->AddLine(ImVec2(a.x + 3, a.y + 2), ImVec2(a.x + 3, b.y - 2), hc, 2);
        dl->AddLine(ImVec2(b.x - 3, a.y + 2), ImVec2(b.x - 3, b.y - 2), hc, 2);
    } else {
        dl->AddLine(ImVec2(a.x + 2, a.y + 3), ImVec2(b.x - 2, a.y + 3), hc, 2);
        dl->AddLine(ImVec2(a.x + 2, b.y - 3), ImVec2(b.x - 2, b.y - 3), hc, 2);
    }
    if (hov && !ImGui::IsItemActive()) ImGui::SetTooltip("Arraste o meio para rolar • arraste as pontas para aproximar/afastar (zoom)");
    ImGui::PopID();
    return changed;
}

std::string Ellipsize(const std::string& s, float maxWidth) {
    if (maxWidth <= 0) return "";
    if (ImGui::CalcTextSize(s.c_str()).x <= maxWidth) return s;
    const char* ell = "…";
    float ew = ImGui::CalcTextSize(ell).x;
    // recua por caracteres UTF-8 inteiros até caber
    size_t end = s.size();
    while (end > 0) {
        do { --end; } while (end > 0 && ((unsigned char)s[end] & 0xC0) == 0x80);
        if (ImGui::CalcTextSize(s.c_str(), s.c_str() + end).x + ew <= maxWidth) return s.substr(0, end) + ell;
    }
    return ew <= maxWidth ? ell : "";
}

void TextEllipsis(const std::string& s, float maxWidth) {
    std::string e = Ellipsize(s, maxWidth);
    ImGui::TextUnformatted(e.c_str());
    if (e != s && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.c_str());
}

void SameLineIfFits(float nextWidth, float spacing) {
    float sp = spacing < 0 ? ImGui::GetStyle().ItemSpacing.x : spacing;
    float lastEnd = ImGui::GetItemRectMax().x;
    float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    if (lastEnd + sp + nextWidth <= right) ImGui::SameLine(0, sp);
}

void LabelRow(const char* label) {
    float x0 = ImGui::GetCursorPosX();
    float w = ImGui::GetContentRegionAvail().x;
    float lw = clampv(w * 0.36f, 56.f, 150.f);
    ImGui::AlignTextToFramePadding();
    TextEllipsis(label, lw - 6);
    ImGui::SameLine(x0 + lw);
    ImGui::SetNextItemWidth(-1);
}

bool Splitter(const char* id, bool vertical, float thickness, float length, float* value, float minV, float maxV, float sign) {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::PushID(id);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz = vertical ? ImVec2(thickness, length) : ImVec2(length, thickness);
    ImGui::InvisibleButton("##spl", sz);
    bool changed = false;
    bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    if (hov || act) ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
    if (act) {
        float d = vertical ? io.MouseDelta.x : io.MouseDelta.y;
        if (d != 0) { *value = clampv(*value + d * sign, minV, maxV); changed = true; }
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 c = act ? IM_COL32(255, 196, 92, 255) : (hov ? IM_COL32(120, 130, 150, 255) : IM_COL32(58, 64, 78, 255));
    if (vertical) {
        float cx = p.x + thickness * 0.5f;
        dl->AddLine(ImVec2(cx, p.y + 4), ImVec2(cx, p.y + length - 4), c, hov || act ? 3.f : 1.f);
        for (int k = -1; k <= 1; ++k) dl->AddCircleFilled(ImVec2(cx, p.y + length * 0.5f + k * 6), 1.6f, c);
    } else {
        float cy = p.y + thickness * 0.5f;
        dl->AddLine(ImVec2(p.x + 4, cy), ImVec2(p.x + length - 4, cy), c, hov || act ? 3.f : 1.f);
        for (int k = -1; k <= 1; ++k) dl->AddCircleFilled(ImVec2(p.x + length * 0.5f + k * 6, cy), 1.6f, c);
    }
    ImGui::PopID();
    return changed;
}

}  // namespace ui
}  // namespace sn

namespace sn {
namespace ui {
// vista de cima da cabeça: arraste o ponto para mudar azimute e distância (escala logarítmica)
bool SpatialPad(const char* id, float* az, float* dist, float spread, float size) {
    ImGui::PushID(id);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("pad", ImVec2(size, size));
    bool changed = false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 c(p0.x + size * 0.5f, p0.y + size * 0.5f);
    float R = size * 0.46f;
    auto distToR = [&](float d) { return R * (0.18f + 0.82f * (std::log(clampv(d, 0.2f, 20.f) / 0.2f) / std::log(100.f))); };
    auto rToDist = [&](float r) { float t = clampv((r / R - 0.18f) / 0.82f, 0.f, 1.f); return 0.2f * std::pow(100.f, t); };
    if (ImGui::IsItemActive()) {
        ImVec2 m = ImGui::GetIO().MousePos;
        float dx = m.x - c.x, dy = m.y - c.y;
        float a = std::atan2(dx, -dy) * 180.f / (float)PI;
        if (ImGui::GetIO().KeyShift) a = std::round(a / 15.f) * 15.f;
        *az = a;
        *dist = rToDist(std::sqrt(dx * dx + dy * dy));
        changed = true;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) { *az = 0; *dist = 1.5f; changed = true; }
    dl->AddCircleFilled(c, R, IM_COL32(28, 32, 40, 255), 48);
    for (float d : {0.5f, 1.f, 2.f, 5.f, 10.f}) dl->AddCircle(c, distToR(d), IM_COL32(60, 66, 80, 255), 48, 1.f);
    dl->AddLine(ImVec2(c.x, c.y - R), ImVec2(c.x, c.y + R), IM_COL32(50, 56, 68, 255));
    dl->AddLine(ImVec2(c.x - R, c.y), ImVec2(c.x + R, c.y), IM_COL32(50, 56, 68, 255));
    // cabeça (nariz para cima) e orelhas
    float hr = R * 0.12f;
    dl->AddCircleFilled(c, hr, IM_COL32(150, 150, 160, 255), 24);
    dl->AddTriangleFilled(ImVec2(c.x - hr * 0.35f, c.y - hr * 0.9f), ImVec2(c.x + hr * 0.35f, c.y - hr * 0.9f), ImVec2(c.x, c.y - hr * 1.45f), IM_COL32(150, 150, 160, 255));
    dl->AddCircleFilled(ImVec2(c.x - hr, c.y), hr * 0.28f, IM_COL32(120, 120, 130, 255));
    dl->AddCircleFilled(ImVec2(c.x + hr, c.y), hr * 0.28f, IM_COL32(120, 120, 130, 255));
    float r = distToR(*dist);
    auto dot = [&](float a, ImU32 col, float rad) {
        float ra = a * (float)PI / 180.f;
        ImVec2 q(c.x + std::sin(ra) * r, c.y - std::cos(ra) * r);
        dl->AddCircleFilled(q, rad, col, 16);
        return q;
    };
    if (spread >= 1.f) {
        ImVec2 a = dot(*az - spread * 0.5f, IM_COL32(90, 170, 230, 255), size * 0.035f);
        ImVec2 b = dot(*az + spread * 0.5f, IM_COL32(230, 120, 90, 255), size * 0.035f);
        dl->AddLine(a, b, IM_COL32(200, 200, 200, 90), 1.f);
    }
    dot(*az, IM_COL32(255, 196, 92, 255), size * 0.05f);
    dl->AddText(ImVec2(c.x - 4, p0.y), IM_COL32(140, 150, 170, 255), "F");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Azimute %.0f°  ·  %.2f m\nArraste o ponto; Shift = passos de 15°; duplo clique = frente", *az, *dist);
    ImGui::PopID();
    return changed;
}
}  // namespace ui
}  // namespace sn
