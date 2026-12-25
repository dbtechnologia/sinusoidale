// Sinusoïdale — editores: piano roll, sequenciador de passos, áudio, baterista e músico de sessão
#include <SDL.h>
#include "app.h"
#include "imgui_internal.h"

namespace sn {

static bool isBlackKey(int p) {
    int k = p % 12;
    return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
}

static bool inScale(int pitch, int root, bool minor) {
    static const int maj[] = {0, 2, 4, 5, 7, 9, 11}, mnr[] = {0, 2, 3, 5, 7, 8, 10};
    int d = ((pitch - root) % 12 + 12) % 12;
    for (int i = 0; i < 7; ++i) if ((minor ? mnr : maj)[i] == d) return true;
    return false;
}

void App::drawBottom(float w, float h) {
    ImGui::BeginChild("bottom", ImVec2(w, h), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    if (ImGui::RadioButton("Editor", bottomTab_ == 0)) bottomTab_ = 0;
    ImGui::SameLine();
    if (ImGui::RadioButton("Mixer", bottomTab_ == 1)) bottomTab_ = 1;
    ImGui::SameLine(0, 20);
    if (bottomTab_ == 1) {
        ImGui::TextDisabled("Arraste os faders • duplo clique volta a 0 dB • clique em um efeito para editá-lo");
        drawMixer(ImGui::GetContentRegionAvail().y);
        ImGui::EndChild();
        return;
    }
    Track* owner = nullptr;
    Region* r = editRegion(&owner);
    if (!r || !owner) {
        ImGui::TextDisabled("Dê um duplo clique em uma região para editá-la. Em trilhas de instrumento, duplo clique em área vazia cria uma região.");
        ImGui::EndChild();
        return;
    }
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(regionColor(*r, *owner)), "%s", r->name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("— %s", owner->name.c_str());
    float avail = ImGui::GetContentRegionAvail().x;
    if (!r->midi) {
        ImGui::Separator();
        drawAudioEditor(*r, *owner, avail, ImGui::GetContentRegionAvail().y);
        ImGui::EndChild();
        return;
    }
    bool drums = owner->instId == "drums" || owner->instId == "padkit";
    ImGui::SameLine(0, 20);
    if (ImGui::RadioButton("Piano roll", editorMode_ == 0)) editorMode_ = 0;
    if (drums) {
        ImGui::SameLine();
        if (ImGui::RadioButton("Passos", editorMode_ == 1)) editorMode_ = 1;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Partitura", editorMode_ == 2)) editorMode_ = 2;
    help("Partitura: mostra as notas em pauta dupla (claves de sol e fá) com a armadura da tonalidade do projeto.");
    float side = r->gen ? clampv(330.f * settings_.uiScale, 220.f, ImGui::GetContentRegionAvail().x * 0.34f) : 0.f;
    float eh = ImGui::GetContentRegionAvail().y;
    if (r->gen) {
        ImGui::BeginChild("genpanel", ImVec2(side, eh), ImGuiChildFlags_Borders);
        if (r->gen == 1) drawDrummerEditor(*r, *owner, side);
        else drawSessionEditor(*r, *owner, side);
        ImGui::EndChild();
        ImGui::SameLine();
    }
    float ew = ImGui::GetContentRegionAvail().x;
    if (drums && editorMode_ == 1) drawStepSequencer(*r, *owner, ew, eh);
    else if (editorMode_ == 2) drawScore(*r, *owner, ew, eh);
    else drawPianoRoll(*r, *owner, ew, eh);
    ImGui::EndChild();
}

// ===========================================================================
void App::drawPianoRoll(Region& r, Track& t, float w, float h) {
    ImGuiIO& io = ImGui::GetIO();
    float sc = settings_.uiScale;
    ImGui::BeginChild("pianoroll", ImVec2(w, h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    // barra de ferramentas
    ui::ToggleButton("Lápis", &pencil_, IM_COL32(236, 196, 80, 255));
    help("Lápis: clique na grade para desenhar notas e arraste para definir a duração. Sem o lápis, use duplo clique.");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clique para desenhar notas (sem lápis: duplo clique)");
    ui::SameLineIfFits(90 * sc);
    static const char* lens[] = {"1/1", "1/2", "1/4", "1/8", "1/16", "1/32"};
    static const float lenv[] = {4, 2, 1, 0.5f, 0.25f, 0.125f};
    int li = 4;
    for (int i = 0; i < 6; ++i) if (std::fabs(noteLen_ - lenv[i]) < 1e-4) li = i;
    ImGui::SetNextItemWidth(64 * sc);
    if (ImGui::Combo("##len", &li, lens, 6)) noteLen_ = lenv[li];
    ui::SameLineIfFits(90 * sc);
    bool anySel = false;
    for (auto& n : r.notes) if (n.sel) anySel = true;
    auto apply = [&](auto fn, const char* what) {
        { std::lock_guard<std::mutex> lk(engine_.mtx); fn(); if (t.inst) t.inst->allNotesOff(); }
        r.gen = 0;
        commit(what);
    };
    if (ImGui::Button("Quantizar")) apply([&] { quantizeNotes(r.notes, gridBeats(), 1.f, anySel, swing_); }, "quantizar");
    help("Alinha o início das notas (selecionadas, ou todas) à grade. Use o swing ao lado para um balanço mais humano.");
    ui::SameLineIfFits(90 * sc);
    if (ImGui::Button("Q 50%")) apply([&] { quantizeNotes(r.notes, gridBeats(), 0.5f, anySel, swing_); }, "quantizar");
    ui::SameLineIfFits(90 * sc);
    ImGui::SetNextItemWidth(80 * sc);
    ImGui::SliderFloat("##swing", &swing_, 0, 1, "Swing %.2f");
    help("Swing: atrasa as subdivisões ímpares da grade na quantização (0 = reto, 0,33 ≈ tercina, 1 = máximo).");
    ui::SameLineIfFits(90 * sc);
    if (ImGui::Button("Humanizar")) apply([&] { humanizeNotes(r.notes, 0.02, 0.08f, SDL_GetTicks(), anySel); }, "humanizar");
    ui::SameLineIfFits(90 * sc);
    if (ImGui::Button("Legato")) apply([&] {
        std::vector<Note*> v;
        for (auto& n : r.notes) if (!anySel || n.sel) v.push_back(&n);
        std::sort(v.begin(), v.end(), [](Note* a, Note* b) { return a->start < b->start; });
        for (size_t i = 0; i + 1 < v.size(); ++i) {
            size_t j = i + 1;
            while (j < v.size() && v[j]->start <= v[i]->start + 1e-6) ++j;
            if (j < v.size()) v[i]->length = v[j]->start - v[i]->start;
        }
    }, "legato");
    ui::SameLineIfFits(90 * sc);
    if (ImGui::Button("-8va")) apply([&] { for (auto& n : r.notes) if (!anySel || n.sel) n.pitch = std::max(0, n.pitch - 12); }, "transpor");
    ui::SameLineIfFits(90 * sc);
    if (ImGui::Button("+8va")) apply([&] { for (auto& n : r.notes) if (!anySel || n.sel) n.pitch = std::min(127, n.pitch + 12); }, "transpor");
    ui::SameLineIfFits(90 * sc);
    float velAll = 0;
    int cnt = 0;
    for (auto& n : r.notes) if (!anySel || n.sel) { velAll += n.vel; ++cnt; }
    velAll = cnt ? velAll / cnt * 127 : 100;
    ImGui::SetNextItemWidth(110 * sc);
    if (ImGui::SliderFloat("##vel", &velAll, 1, 127, "Vel. %.0f")) {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        for (auto& n : r.notes) if (!anySel || n.sel) n.vel = velAll / 127.f;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) { r.gen = 0; commit("velocidade"); }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    float keyW = 54 * sc, rulerH = 18 * sc, velH = std::min(64 * sc, ImGui::GetContentRegionAvail().y * 0.22f), sbT = 14 * sc;
    ImVec2 o = ImGui::GetCursorScreenPos();
    float areaW = ImGui::GetContentRegionAvail().x - sbT - 2, areaH = ImGui::GetContentRegionAvail().y - sbT - 3;
    float gx0 = o.x + keyW, gw = areaW - keyW;
    double ppb = rollPxPerBeat_;
    float rowH = rollRowH_ * sc;
    auto xOf = [&](double b) { return gx0 + (float)(b * ppb) - rollScrollX_; };
    auto beatOf = [&](float x) { return (x - gx0 + rollScrollX_) / ppb; };
    double maxB = std::max(r.length + 8.0, (double)gw / ppb);
    rollScrollX_ = clampv(rollScrollX_, 0.f, std::max(0.f, (float)(maxB * ppb - gw)));

    // régua
    dl->AddRectFilled(ImVec2(gx0, o.y), ImVec2(gx0 + gw, o.y + rulerH), IM_COL32(34, 38, 47, 255));
    dl->PushClipRect(ImVec2(gx0, o.y), ImVec2(gx0 + gw, o.y + rulerH), true);
    double bpb = proj_->beatsPerBar();
    auto isBarStart = [&](double absBeat) {
        int bb, nn, dd;
        double in;
        proj_->beatToBar(absBeat + 1e-7, bb, in, nn, dd);
        return in < 1e-4;
    };
    (void)bpb;
    for (double b = std::floor(beatOf(gx0)); b <= beatOf(gx0 + gw); b += 1) {
        double abs = r.start + b;
        bool bar = isBarStart(abs);
        float x = xOf(b);
        dl->AddLine(ImVec2(x, o.y + (bar ? 2 : rulerH - 5)), ImVec2(x, o.y + rulerH), IM_COL32(120, 128, 140, 255));
        if (bar) {
            int bb, nn, dd;
            double in;
            proj_->beatToBar(abs + 1e-7, bb, in, nn, dd);
            char nb[16]; snprintf(nb, sizeof nb, "%d", bb + 1);
            dl->AddText(ImVec2(x + 3, o.y + 1), IM_COL32(200, 205, 212, 255), nb);
        }
    }
    dl->AddRectFilled(ImVec2(xOf(r.length), o.y), ImVec2(gx0 + gw, o.y + rulerH), IM_COL32(0, 0, 0, 90));
    dl->PopClipRect();
    ImGui::SetCursorScreenPos(ImVec2(gx0, o.y));
    ImGui::InvisibleButton("##rruler", ImVec2(std::max(1.f, gw), rulerH));
    if (ImGui::IsItemActive()) engine_.setPosition(std::max(0.0, r.start + snapBeat(beatOf(io.MousePos.x))));

    // grade de notas (rolagem vertical)
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rulerH));
    float gridH = areaH - rulerH - velH - 4;
    if (rollScrollToNotes_) {
        int lo = 127, hi = 0;
        for (auto& n : r.notes) { lo = std::min(lo, n.pitch); hi = std::max(hi, n.pitch); }
        int center = r.notes.empty() ? (t.instId == "drums" ? 42 : 64) : (lo + hi) / 2;
        rollScrollY_ = std::max(0.f, (127 - center) * rowH - gridH * 0.5f);
        rollScrollX_ = 0;
        rollScrollToNotes_ = false;
    }
    rollScrollY_ = clampv(rollScrollY_, 0.f, std::max(0.f, 128 * rowH - gridH));
    ImGui::SetNextWindowScroll(ImVec2(0, rollScrollY_));
    ImGui::BeginChild("rollgrid", ImVec2(areaW, gridH), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    ImDrawList* g = ImGui::GetWindowDrawList();
    ImVec2 go = ImGui::GetCursorScreenPos();
    float totalH = 128 * rowH;
    auto yOf = [&](int p) { return go.y + (127 - p) * rowH; };
    float visTop = ImGui::GetWindowPos().y, visBot = visTop + gridH;
    // teclado
    for (int p = 0; p < 128; ++p) {
        float y = yOf(p);
        if (y + rowH < visTop || y > visBot) continue;
        bool blk = isBlackKey(p);
        bool held = false;
        for (auto& kv : kbHeld_) if (kv.second == p) held = true;
        if (previewNote_ == p) held = true;
        g->AddRectFilled(ImVec2(go.x, y), ImVec2(go.x + keyW - 2, y + rowH - 1),
                         held ? IM_COL32(64, 196, 186, 255) : (blk ? IM_COL32(30, 32, 38, 255) : IM_COL32(220, 222, 226, 255)));
        if (p % 12 == 0) {
            char nb[16]; snprintf(nb, sizeof nb, "C%d", p / 12 - 1);
            g->AddText(ImVec2(go.x + keyW - 26 * sc, y + (rowH - ImGui::GetFontSize()) * 0.5f), IM_COL32(30, 30, 36, 255), nb);
        }
        if (t.instId == "drums" && rowH >= 11)
            for (auto& dr : drumRows()) if (dr.note == p) g->AddText(ImVec2(go.x + 2, y), blk ? IM_COL32(200, 200, 210, 255) : IM_COL32(40, 40, 50, 255), dr.name);
    }
    ImGui::SetCursorScreenPos(go);
    ImGui::InvisibleButton("##keys", ImVec2(keyW - 2, totalH));
    if (ImGui::IsItemActive()) {
        int p = 127 - (int)((io.MousePos.y - go.y) / rowH);
        if (p != previewNote_) {
            if (previewNote_ >= 0) engine_.sendLive({t.id, 0, (uint8_t)previewNote_, 0});
            if (p >= 0 && p < 128) engine_.sendLive({t.id, 1, (uint8_t)p, 100});
            previewNote_ = p;
        }
    } else if (previewNote_ >= 0 && ndrag_ == NDNone) {
        engine_.sendLive({t.id, 0, (uint8_t)previewNote_, 0});
        previewNote_ = -1;
    }

    // área de notas
    ImGui::SetCursorScreenPos(ImVec2(gx0, go.y));
    ImGui::InvisibleButton("##notes", ImVec2(std::max(1.f, gw), totalH));
    bool hovered = ImGui::IsItemHovered();
    ImVec2 mp = io.MousePos;
    g->PushClipRect(ImVec2(gx0, visTop), ImVec2(gx0 + gw, visBot), true);
    for (int p = 0; p < 128; ++p) {
        float y = yOf(p);
        if (y + rowH < visTop || y > visBot) continue;
        ImU32 c = isBlackKey(p) ? IM_COL32(28, 31, 38, 255) : IM_COL32(34, 38, 46, 255);
        if (!inScale(p, proj_->keyRoot, proj_->keyMinor)) c = IM_COL32(24, 26, 32, 255);
        g->AddRectFilled(ImVec2(gx0, y), ImVec2(gx0 + gw, y + rowH), c);
        if (p % 12 == 0) g->AddLine(ImVec2(gx0, y + rowH), ImVec2(gx0 + gw, y + rowH), IM_COL32(60, 66, 80, 255));
    }
    double gb = gridBeats();
    double step = gb * ppb < 6 ? 1.0 : gb;
    for (double b = std::floor(beatOf(gx0) / step) * step; b <= beatOf(gx0 + gw); b += step) {
        double abs = r.start + b;
        bool bar = isBarStart(abs), beat = std::fmod(abs + 1e-6, 1.0) < 1e-3;
        g->AddLine(ImVec2(xOf(b), visTop), ImVec2(xOf(b), visBot), bar ? IM_COL32(80, 88, 104, 255) : beat ? IM_COL32(52, 58, 70, 255) : IM_COL32(40, 44, 54, 255));
    }
    g->AddRectFilled(ImVec2(xOf(r.length), visTop), ImVec2(gx0 + gw, visBot), IM_COL32(0, 0, 0, 100));
    g->AddRectFilled(ImVec2(gx0, visTop), ImVec2(xOf(0), visBot), IM_COL32(0, 0, 0, 100));

    // detecção de nota sob o mouse
    int hoverNote = -1;
    bool hoverEdge = false;
    for (int i = (int)r.notes.size() - 1; i >= 0; --i) {
        const Note& n = r.notes[i];
        float x0 = xOf(n.start), x1 = xOf(n.start + n.length), y0 = yOf(n.pitch);
        if (mp.x >= x0 && mp.x <= x1 && mp.y >= y0 && mp.y < y0 + rowH) {
            hoverNote = i;
            hoverEdge = mp.x > x1 - std::min(7.f, (x1 - x0) * 0.35f);
            break;
        }
    }
    if (hovered && hoverNote >= 0 && hoverEdge && ndrag_ == NDNone) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    // desenho das notas
    ImU32 base = regionColor(r, t);
    for (auto& n : r.notes) {
        float x0 = xOf(n.start), x1 = xOf(n.start + n.length), y0 = yOf(n.pitch);
        if (x1 < gx0 || x0 > gx0 + gw || y0 + rowH < visTop || y0 > visBot) continue;
        bool outside = n.start >= r.length || n.start < 0;
        float a = outside ? 0.35f : (0.45f + 0.55f * n.vel);
        g->AddRectFilled(ImVec2(x0 + 0.5f, y0 + 1), ImVec2(std::max(x0 + 3, x1 - 0.5f), y0 + rowH - 1), colorWithAlpha(base, a), 2);
        g->AddRect(ImVec2(x0 + 0.5f, y0 + 1), ImVec2(std::max(x0 + 3, x1 - 0.5f), y0 + rowH - 1),
                   n.sel ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 0, 0, 120), 2, 0, n.sel ? 2.f : 1.f);
        if (rowH >= 12 && x1 - x0 > 26) g->AddText(ImVec2(x0 + 3, y0 + (rowH - ImGui::GetFontSize()) * 0.5f), IM_COL32(15, 15, 20, 230), noteName(n.pitch).c_str());
    }

    auto previewOn = [&](int p) {
        if (previewNote_ >= 0) engine_.sendLive({t.id, 0, (uint8_t)previewNote_, 0});
        engine_.sendLive({t.id, 1, (uint8_t)p, 100});
        previewNote_ = p;
    };

    if (ImGui::IsItemActivated()) {
        ndStart_ = mp;
        ndCur_ = mp;
        double b = beatOf(mp.x);
        int pitch = clampv(127 - (int)((mp.y - go.y) / rowH), 0, 127);
        if (hoverNote >= 0) {
            Note& n = r.notes[hoverNote];
            if (io.KeyShift) n.sel = !n.sel;
            else if (!n.sel) { for (auto& x : r.notes) x.sel = false; n.sel = true; }
            ndAnchor_ = hoverNote;
            ndrag_ = hoverEdge ? NDResize : NDMove;
            if (io.KeyCtrl && ndrag_ == NDMove) {   // Ctrl+arrastar duplica
                std::lock_guard<std::mutex> lk(engine_.mtx);
                std::vector<Note> copies;
                for (auto& x : r.notes) if (x.sel) { Note c = x; c.sel = false; copies.push_back(c); }
                for (auto& c : copies) r.notes.push_back(c);
            }
            ndOrig_ = r.notes;
            previewOn(r.notes[ndAnchor_].pitch);
        } else if (pencil_ || ImGui::IsMouseDoubleClicked(0)) {
            Note n;
            double len = noteLen_;
            n.start = snapOn_ ? std::floor(b / gridBeats() + 1e-9) * gridBeats() : b;
            n.start = std::max(0.0, n.start);
            n.length = len;
            n.pitch = pitch;
            n.vel = kbVelocity_ / 127.f;
            n.sel = true;
            {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                for (auto& x : r.notes) x.sel = false;
                r.notes.push_back(n);
            }
            ndAnchor_ = (int)r.notes.size() - 1;
            ndOrig_ = r.notes;
            ndrag_ = NDDraw;
            previewOn(pitch);
        } else {
            if (!io.KeyShift) for (auto& x : r.notes) x.sel = false;
            ndrag_ = NDBox;
        }
    }
    if (ImGui::IsItemActive() && ndrag_ != NDNone) {
        ndCur_ = mp;
        double db = (mp.x - ndStart_.x) / ppb;
        if (ndrag_ == NDMove && ndAnchor_ >= 0 && ndAnchor_ < (int)ndOrig_.size()) {
            const Note& a = ndOrig_[ndAnchor_];
            double ns = snapOn_ && !io.KeyAlt ? std::round((a.start + db) / gridBeats()) * gridBeats() : a.start + db;
            double d = ns - a.start;
            int dp = (int)std::lround(-(mp.y - ndStart_.y) / rowH);
            double minStart = 1e9;
            int minP = 127, maxP = 0;
            for (auto& n : ndOrig_) if (n.sel) { minStart = std::min(minStart, n.start); minP = std::min(minP, n.pitch); maxP = std::max(maxP, n.pitch); }
            d = std::max(d, -minStart);
            dp = clampv(dp, -minP, 127 - maxP);
            std::lock_guard<std::mutex> lk(engine_.mtx);
            for (size_t i = 0; i < r.notes.size() && i < ndOrig_.size(); ++i)
                if (ndOrig_[i].sel) { r.notes[i].start = ndOrig_[i].start + d; r.notes[i].pitch = ndOrig_[i].pitch + dp; }
            int np = r.notes[ndAnchor_].pitch;
            if (np != previewNote_) previewOn(np);
        } else if ((ndrag_ == NDResize || ndrag_ == NDDraw) && ndAnchor_ >= 0 && ndAnchor_ < (int)ndOrig_.size()) {
            std::lock_guard<std::mutex> lk(engine_.mtx);
            const Note& a = ndOrig_[ndAnchor_];
            double end = a.start + a.length + db;
            if (snapOn_ && !io.KeyAlt) end = std::round(end / gridBeats()) * gridBeats();
            double dl2 = end - (a.start + a.length);
            for (size_t i = 0; i < r.notes.size() && i < ndOrig_.size(); ++i)
                if (ndOrig_[i].sel) r.notes[i].length = std::max(1.0 / 64, ndOrig_[i].length + dl2);
        } else if (ndrag_ == NDBox) {
            ImVec2 a(std::min(ndStart_.x, mp.x), std::min(ndStart_.y, mp.y)), b(std::max(ndStart_.x, mp.x), std::max(ndStart_.y, mp.y));
            g->AddRectFilled(a, b, IM_COL32(64, 196, 186, 40));
            g->AddRect(a, b, IM_COL32(64, 196, 186, 200));
        }
        if (mp.x > gx0 + gw - 16) rollScrollX_ += 6;
        if (mp.x < gx0 + 16) rollScrollX_ = std::max(0.f, rollScrollX_ - 6);
    }
    if (ImGui::IsItemDeactivated()) {
        if (ndrag_ == NDBox) {
            ImVec2 a(std::min(ndStart_.x, mp.x), std::min(ndStart_.y, mp.y)), b(std::max(ndStart_.x, mp.x), std::max(ndStart_.y, mp.y));
            for (auto& n : r.notes) {
                float x0 = xOf(n.start), x1 = xOf(n.start + n.length), y0 = yOf(n.pitch);
                if (x1 >= a.x && x0 <= b.x && y0 + rowH >= a.y && y0 <= b.y) n.sel = true;
            }
            if (b.x - a.x < 3 && b.y - a.y < 3) engine_.setPosition(r.start + snapBeat(beatOf(mp.x)));
        } else if (ndrag_ != NDNone) {
            r.gen = 0;
            if (t.inst) t.inst->allNotesOff();
            commit("editar notas");
        }
        if (previewNote_ >= 0) { engine_.sendLive({t.id, 0, (uint8_t)previewNote_, 0}); previewNote_ = -1; }
        ndrag_ = NDNone;
    }
    if (hovered && ImGui::IsMouseClicked(1) && hoverNote >= 0) {
        { std::lock_guard<std::mutex> lk(engine_.mtx); r.notes.erase(r.notes.begin() + hoverNote); if (t.inst) t.inst->allNotesOff(); }
        r.gen = 0;
        commit("apagar nota");
    }
    // cursor de reprodução
    float phx = xOf(engine_.position() - r.start);
    g->AddLine(ImVec2(phx, visTop), ImVec2(phx, visBot), IM_COL32(255, 255, 255, 200), 1.5f);
    g->PopClipRect();

    // teclado: atalhos do editor quando o mouse está sobre ele
    bool rollHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (rollHovered && !io.WantTextInput && !showKeyboard_) {
        bool sel = false;
        for (auto& n : r.notes) if (n.sel) sel = true;
        if (sel && (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            { std::lock_guard<std::mutex> lk(engine_.mtx);
              r.notes.erase(std::remove_if(r.notes.begin(), r.notes.end(), [](const Note& n) { return n.sel; }), r.notes.end());
              if (t.inst) t.inst->allNotesOff(); }
            r.gen = 0;
            commit("apagar notas");
        }
        int dp = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) dp = io.KeyShift ? 12 : 1;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) dp = io.KeyShift ? -12 : -1;
        if (dp && sel) {
            { std::lock_guard<std::mutex> lk(engine_.mtx); for (auto& n : r.notes) if (n.sel) n.pitch = clampv(n.pitch + dp, 0, 127); if (t.inst) t.inst->allNotesOff(); }
            commit("transpor");
        }
        double dx = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) dx = -gridBeats();
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) dx = gridBeats();
        if (dx != 0 && sel) {
            { std::lock_guard<std::mutex> lk(engine_.mtx); for (auto& n : r.notes) if (n.sel) n.start = std::max(0.0, n.start + dx); }
            commit("mover notas");
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) {
            { std::lock_guard<std::mutex> lk(engine_.mtx); quantizeNotes(r.notes, gridBeats(), 1.f, sel, swing_); }
            commit("quantizar");
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) for (auto& n : r.notes) n.sel = true;
    }
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheel != 0) {
        if (io.KeyCtrl) {
            double mb = beatOf(mp.x);
            rollPxPerBeat_ = clampv(rollPxPerBeat_ * std::pow(1.15f, io.MouseWheel), 10.f, 600.f);
            rollScrollX_ = std::max(0.f, (float)(mb * rollPxPerBeat_) - (mp.x - gx0));
        } else if (io.KeyShift) rollScrollX_ = std::max(0.f, rollScrollX_ - io.MouseWheel * 60.f);
        else if (io.KeyAlt) rollRowH_ = clampv(rollRowH_ * std::pow(1.12f, io.MouseWheel), 5.f, 40.f);
        else rollScrollY_ = std::max(0.f, rollScrollY_ - io.MouseWheel * rowH * 3);
    }
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheelH != 0)
        rollScrollX_ = std::max(0.f, rollScrollX_ - io.MouseWheelH * 60.f);
    ImGui::EndChild();

    // faixa de velocidade
    ImVec2 vo(gx0, o.y + rulerH + gridH + 4);
    dl->AddRectFilled(ImVec2(o.x, vo.y), ImVec2(gx0 + gw, vo.y + velH), IM_COL32(22, 25, 31, 255));
    dl->AddText(ImVec2(o.x + 4, vo.y + 4), IM_COL32(140, 146, 158, 255), "Vel.");
    ImGui::SetCursorScreenPos(vo);
    ImGui::InvisibleButton("##vel", ImVec2(std::max(1.f, gw), velH));
    dl->PushClipRect(vo, ImVec2(gx0 + gw, vo.y + velH), true);
    for (auto& n : r.notes) {
        float x = xOf(n.start);
        float top = vo.y + velH - n.vel * (velH - 6);
        ImU32 c = n.sel ? IM_COL32(255, 255, 255, 255) : colorWithAlpha(base, 0.9f);
        dl->AddLine(ImVec2(x + 1, vo.y + velH), ImVec2(x + 1, top), c, 2);
        dl->AddCircleFilled(ImVec2(x + 1, top), 3, c);
    }
    dl->PopClipRect();
    if (ImGui::IsItemActive()) {
        float v = clampv((vo.y + velH - io.MousePos.y) / (velH - 6), 0.02f, 1.f);
        std::lock_guard<std::mutex> lk(engine_.mtx);
        bool anyS = false;
        for (auto& n : r.notes) if (n.sel) anyS = true;
        for (auto& n : r.notes) {
            float x = xOf(n.start);
            if (std::fabs(x - io.MousePos.x) < 4 && (!anyS || n.sel || !io.KeyShift)) n.vel = v;
        }
    }
    if (ImGui::IsItemDeactivated()) { r.gen = 0; commit("velocidade"); }
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheelH != 0)
        rollScrollX_ = std::max(0.f, rollScrollX_ - io.MouseWheelH * 60.f);
    // barras com zoom: vertical (altura das teclas) e horizontal (tempo)
    {
        ImGui::SetCursorScreenPos(ImVec2(o.x + areaW + 2, o.y + rulerH));
        float rz = rollRowH_ * sc;
        if (ui::ZoomScrollbar("rvz", &rollScrollY_, &rz, 128, gridH, ImVec2(sbT, gridH), false, 5.f * sc, 40.f * sc)) rollRowH_ = rz / sc;
        help("Arraste o meio para rolar as notas; as pontas aumentam ou diminuem a altura das teclas (Alt+roda também).");
        ImGui::SetCursorScreenPos(ImVec2(gx0, o.y + areaH + 3));
        float hz = rollPxPerBeat_;
        if (ui::ZoomScrollbar("rhz", &rollScrollX_, &hz, maxB, gw, ImVec2(gw, sbT), true, 10.f, 600.f)) rollPxPerBeat_ = hz;
        help("Arraste o meio para rolar no tempo; as pontas esticam ou encolhem a grade (Ctrl+roda também).");
    }
    ImGui::EndChild();
}

// ===========================================================================
void App::drawStepSequencer(Region& r, Track& t, float w, float h) {
    float sc = settings_.uiScale;
    ImGui::BeginChild("steps", ImVec2(w, h), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& rows = drumRows();
    int steps = std::max(1, (int)std::lround(r.length * 4));
    float labelW = 130 * sc;
    float cell = std::max(16.f * sc, std::min(30.f * sc, (w - labelW - 20) / std::min(steps, 32)));
    float rowH = std::max(14.f * sc, std::min(24.f * sc, (h - 30) / (float)rows.size()));
    ImVec2 o = ImGui::GetCursorScreenPos();
    double ph = engine_.position() - r.start;
    int phStep = (ph >= 0 && ph < r.length) ? (int)(ph * 4) : -1;
    ImGui::TextDisabled("Clique liga/desliga • botão direito alterna a intensidade • Shift+clique: acento");
    o.y += ImGui::GetTextLineHeightWithSpacing();
    bool changed = false;
    for (size_t ri = 0; ri < rows.size(); ++ri) {
        float y = o.y + ri * rowH;
        dl->AddText(ImVec2(o.x + 4, y + (rowH - ImGui::GetFontSize()) * 0.5f), IM_COL32(200, 205, 212, 255), rows[ri].name);
        ImGui::SetCursorScreenPos(ImVec2(o.x, y));
        ImGui::PushID((int)ri);
        if (ImGui::InvisibleButton("##lbl", ImVec2(labelW - 4, rowH - 2))) {
            engine_.sendLive({t.id, 1, (uint8_t)rows[ri].note, 110});
            engine_.sendLive({t.id, 0, (uint8_t)rows[ri].note, 0});
        }
        for (int s = 0; s < steps; ++s) {
            float x = o.x + labelW + s * cell;
            int found = -1;
            for (size_t k = 0; k < r.notes.size(); ++k)
                if (r.notes[k].pitch == rows[ri].note && std::fabs(r.notes[k].start - s * 0.25) < 0.07) { found = (int)k; break; }
            bool beatStart = s % 4 == 0;
            ImU32 bg = s == phStep ? IM_COL32(70, 78, 92, 255) : (((s / 4) % 2) ? IM_COL32(40, 44, 54, 255) : IM_COL32(48, 53, 64, 255));
            dl->AddRectFilled(ImVec2(x + 1, y + 1), ImVec2(x + cell - 1, y + rowH - 1), bg, 3);
            if (found >= 0) {
                float v = r.notes[found].vel;
                dl->AddRectFilled(ImVec2(x + 2, y + 2), ImVec2(x + cell - 2, y + rowH - 2), colorWithAlpha(regionColor(r, t), 0.35f + 0.65f * v), 3);
            }
            if (beatStart) dl->AddLine(ImVec2(x, y), ImVec2(x, y + rowH), IM_COL32(90, 98, 112, 255));
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            ImGui::PushID(s);
            ImGui::InvisibleButton("##c", ImVec2(cell, rowH));
            if (ImGui::IsItemClicked(0)) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                if (found >= 0) r.notes.erase(r.notes.begin() + found);
                else {
                    Note n;
                    n.start = s * 0.25; n.length = 0.25; n.pitch = rows[ri].note;
                    n.vel = ImGui::GetIO().KeyShift ? 1.f : 0.75f;
                    r.notes.push_back(n);
                }
                changed = true;
            }
            if (ImGui::IsItemClicked(1) && found >= 0) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                float& v = r.notes[found].vel;
                v = v > 0.9f ? 0.35f : (v > 0.6f ? 1.f : 0.75f);
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rows.size() * rowH + 4));
    ImGui::Dummy(ImVec2(labelW + steps * cell, 1));
    if (changed) { r.gen = 0; commit("sequenciador de passos"); }
    ImGui::EndChild();
}

// ===========================================================================
void App::drawAudioEditor(Region& r, Track& t, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!r.sample) { ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "Arquivo de áudio ausente: %s", r.samplePath.c_str()); return; }
    const Sample& s = *playSample(r);
    ImGui::Text("%s  •  %.2f s  •  %d Hz", r.samplePath.c_str(), s.durationSec(), s.sampleRate);
    ImGui::SetNextItemWidth(160);
    ImGui::SliderFloat("Ganho", &r.gainDb, -48, 24, "%.1f dB");
    if (ImGui::IsItemDeactivatedAfterEdit()) commit("ganho");
    ImGui::SameLine();
    if (ImGui::Button("Normalizar")) { float pk = s.peakAbs(); if (pk > 1e-6f) { r.gainDb = -0.3f - linToDb(pk); commit("normalizar"); } }
    ImGui::SameLine();
    if (ImGui::Button("Ouvir arquivo")) engine_.preview(r.sample);
    ImGui::SameLine();
    if (ImGui::Button("Parar")) engine_.stopPreview();
    ImGui::SameLine();
    ImGui::TextDisabled("Arraste as alças amarelas para ajustar os fades");
    ImVec2 o = ImGui::GetCursorScreenPos();
    float H = ImGui::GetContentRegionAvail().y - 4, W = w - 8;
    ImGui::InvisibleButton("##wave", ImVec2(W, H));
    dl->AddRectFilled(o, ImVec2(o.x + W, o.y + H), IM_COL32(20, 23, 29, 255), 4);
    double dur = s.durationSec();
    auto xOfSec = [&](double sec) { return o.x + (float)(sec / dur) * W; };
    double regS = r.offsetSec, regE = r.offsetSec + proj_->durationSec(r.start, r.length);
    dl->AddRectFilled(ImVec2(xOfSec(regS), o.y), ImVec2(xOfSec(regE), o.y + H), colorWithAlpha(regionColor(r, t), 0.12f));
    float mid = o.y + H * 0.5f, amp = H * 0.48f;
    size_t nb = s.peaks.size() / 2;
    ImU32 wc = regionColor(r, t);
    for (int x = 0; x < (int)W; ++x) {
        size_t b0 = (size_t)((double)x / W * nb), b1 = std::max(b0 + 1, (size_t)((double)(x + 1) / W * nb));
        float mn = 0, mx = 0;
        for (size_t k = b0; k < b1 && k < nb; ++k) { mn = std::min(mn, s.peaks[k * 2]); mx = std::max(mx, s.peaks[k * 2 + 1]); }
        dl->AddLine(ImVec2(o.x + x, mid - mx * amp), ImVec2(o.x + x, mid - mn * amp + 1), wc);
    }
    dl->AddLine(ImVec2(o.x, mid), ImVec2(o.x + W, mid), IM_COL32(60, 66, 80, 255));
    float fx0 = xOfSec(regS + r.fadeIn), fx1 = xOfSec(regE - r.fadeOut);
    dl->AddLine(ImVec2(xOfSec(regS), o.y + H), ImVec2(fx0, o.y), IM_COL32(236, 196, 80, 255), 1.5f);
    dl->AddLine(ImVec2(fx1, o.y), ImVec2(xOfSec(regE), o.y + H), IM_COL32(236, 196, 80, 255), 1.5f);
    dl->AddCircleFilled(ImVec2(fx0, o.y + 6), 5, IM_COL32(236, 196, 80, 255));
    dl->AddCircleFilled(ImVec2(fx1, o.y + 6), 5, IM_COL32(236, 196, 80, 255));
    static int fadeDrag = 0;
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsItemActivated()) {
        if (std::fabs(io.MousePos.x - fx0) < 8) fadeDrag = 1;
        else if (std::fabs(io.MousePos.x - fx1) < 8) fadeDrag = 2;
        else fadeDrag = 0;
    }
    if (ImGui::IsItemActive() && fadeDrag) {
        double sec = (io.MousePos.x - o.x) / W * dur;
        double len = regE - regS;
        if (fadeDrag == 1) r.fadeIn = clampv(sec - regS, 0.0, len - r.fadeOut);
        else r.fadeOut = clampv(regE - sec, 0.0, len - r.fadeIn);
    }
    if (ImGui::IsItemDeactivated() && fadeDrag) { fadeDrag = 0; commit("fade"); }
    double ph = proj_->beatToSec(engine_.position()) - proj_->beatToSec(r.start) + r.offsetSec;
    if (ph >= regS && ph <= regE) dl->AddLine(ImVec2(xOfSec(ph), o.y), ImVec2(xOfSec(ph), o.y + H), IM_COL32(255, 255, 255, 220), 1.5f);
}

// ===========================================================================
void App::drawDrummerEditor(Region& r, Track& t, float w) {
    (void)t;
    float sc = settings_.uiScale;
    auto& d = r.dp;
    bool changed = false, commitNow = false;
    ImGui::TextColored(ImVec4(0.92f, 0.77f, 0.31f, 1), "Baterista virtual");
    const auto& genres = drummerGenres();
    int cols = 3;
    float bw = (w - 24) / cols;
    for (int i = 0; i < (int)genres.size(); ++i) {
        bool on = d.genre == i;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(60, 120, 130, 255));
        if (ImGui::Button(genres[i].c_str(), ImVec2(bw, 0))) { d.genre = i; r.name = "Baterista — " + genres[i]; changed = commitNow = true; }
        if (on) ImGui::PopStyleColor();
        if (i % cols != cols - 1) ImGui::SameLine(0, 4);
    }
    ImGui::Spacing();
    // XY: simples ↔ complexo  x  suave ↔ forte
    ImGui::TextDisabled("Simples ← → Complexo   (vertical: suave ↔ forte)");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float pad = std::min(w - 20, 220.f * sc), padH = 120 * sc;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##xy", ImVec2(pad, padH));
    dl->AddRectFilled(p, ImVec2(p.x + pad, p.y + padH), IM_COL32(24, 30, 36, 255), 6);
    for (int k = 1; k < 4; ++k) {
        dl->AddLine(ImVec2(p.x + pad * k / 4, p.y), ImVec2(p.x + pad * k / 4, p.y + padH), IM_COL32(44, 52, 60, 255));
        dl->AddLine(ImVec2(p.x, p.y + padH * k / 4), ImVec2(p.x + pad, p.y + padH * k / 4), IM_COL32(44, 52, 60, 255));
    }
    if (ImGui::IsItemActive()) {
        ImVec2 m = ImGui::GetIO().MousePos;
        d.complexity = clampv((m.x - p.x) / pad, 0.f, 1.f);
        d.loudness = clampv(1 - (m.y - p.y) / padH, 0.f, 1.f);
        changed = true;
    }
    if (ImGui::IsItemDeactivated()) commitNow = true;
    ImVec2 dot(p.x + d.complexity * pad, p.y + (1 - d.loudness) * padH);
    dl->AddCircleFilled(dot, 8, IM_COL32(236, 196, 80, 255));
    dl->AddCircle(dot, 12, IM_COL32(236, 196, 80, 120), 0, 2);
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::SliderFloat("Viradas", &d.fills, 0, 1, "%.2f")) changed = true;
    if (ImGui::IsItemDeactivatedAfterEdit()) commitNow = true;
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::SliderFloat("Balanço", &d.swing, 0, 1, "%.2f")) changed = true;
    if (ImGui::IsItemDeactivatedAfterEdit()) commitNow = true;
    if (ImGui::Checkbox("Bumbo", &d.kick)) changed = commitNow = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("Caixa", &d.snare)) changed = commitNow = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("Chimbal", &d.hats)) changed = commitNow = true;
    if (ImGui::Checkbox("Pratos", &d.cymbals)) changed = commitNow = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("Tons", &d.toms)) changed = commitNow = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("Percussão", &d.perc)) changed = commitNow = true;
    if (ImGui::Checkbox("Condução no prato", &d.ride)) changed = commitNow = true;
    if (ImGui::Button("Nova variação", ImVec2(-1, 0))) { d.seed = (int)(SDL_GetTicks() % 99991) + 1; changed = commitNow = true; }
    if (changed) {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        regenerateRegion(r, *proj_);
    }
    if (commitNow) commit("baterista");
}

void App::drawSessionEditor(Region& r, Track& t, float w) {
    (void)t;
    auto& s = r.sp;
    bool changed = false, commitNow = false;
    ImGui::TextColored(ImVec4(0.38f, 0.77f, 0.73f, 1), "Músico de sessão");
    if (chordBufRegion_ != r.id) { snprintf(chordBuf_, sizeof chordBuf_, "%s", s.chords.c_str()); chordBufRegion_ = r.id; }
    ImGui::TextDisabled("Progressão de acordes (cifras separadas por espaço):");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##chords", chordBuf_, sizeof chordBuf_)) { s.chords = chordBuf_; changed = true; }
    if (ImGui::IsItemDeactivatedAfterEdit()) commitNow = true;
    ImGui::TextDisabled("Ex.: C Am7 Dm7 G7  |  F#m7b5 B7 Em  |  Bb/D Eb6 Gsus4");
    const auto& st = sessionStyles();
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::BeginCombo("Estilo", st[clampv(s.style, 0, (int)st.size() - 1)].c_str())) {
        for (int i = 0; i < (int)st.size(); ++i)
            if (ImGui::Selectable(st[i].c_str(), s.style == i)) { s.style = i; r.name = "Sessão — " + st[i]; changed = commitNow = true; }
        ImGui::EndCombo();
    }
    float bpc = (float)s.beatsPerChord;
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::SliderFloat("Tempos/acorde", &bpc, 1, 16, "%.0f")) { s.beatsPerChord = std::round(bpc); changed = true; }
    if (ImGui::IsItemDeactivatedAfterEdit()) commitNow = true;
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::SliderInt("Oitava", &s.octave, -2, 2)) changed = true;
    if (ImGui::IsItemDeactivatedAfterEdit()) commitNow = true;
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::SliderFloat("Complexidade", &s.complexity, 0, 1)) changed = true;
    if (ImGui::IsItemDeactivatedAfterEdit()) commitNow = true;
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::SliderFloat("Intensidade", &s.intensity, 0, 1)) changed = true;
    if (ImGui::IsItemDeactivatedAfterEdit()) commitNow = true;
    if (ImGui::Button("Nova variação", ImVec2(-1, 0))) { s.seed = (int)(SDL_GetTicks() % 99991) + 1; changed = commitNow = true; }
    static std::string err;
    if (changed) {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        regenerateRegion(r, *proj_, &err);
    }
    if (!err.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", err.c_str());
    if (commitNow) commit("músico de sessão");
}

}  // namespace sn
