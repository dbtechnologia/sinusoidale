// Sinusoïdale — grade ao vivo (células em laço) e visualização em partitura
#include <SDL.h>
#include <filesystem>
#include "app.h"
#include "imgui_internal.h"

namespace sn {
namespace fs = std::filesystem;

void App::launchCell(Track& t, int scene) {
    if (!engine_.isPlaying()) engine_.play();
    if (t.playingCell.load() == scene && t.queuedCell.load() == -1) t.queuedCell = -2;
    else t.queuedCell = t.cell(scene) ? scene : -2;
    t.cellPendingBeat = -1;
}

void App::launchScene(int scene) {
    if (!engine_.isPlaying()) engine_.play();
    for (auto& t : proj_->tracks) {
        if (t->isBus() || t->isStack()) continue;
        t->queuedCell = t->cell(scene) ? scene : (t->playingCell.load() >= 0 ? -2 : -1);
        t->cellPendingBeat = -1;
    }
}

void App::drawLiveGrid(float w, float h) {
    ImGuiIO& io = ImGui::GetIO();
    float sc = settings_.uiScale;
    // controles da grade
    const char* qs[] = {"Imediato", "1 tempo", "1 compasso"};
    ImGui::SetNextItemWidth(110 * sc);
    if (ImGui::Combo("Quantização", &proj_->liveQuant, qs, 3)) commit("quantização ao vivo");
    help("Quando uma célula começa a tocar depois do clique: imediatamente, no próximo tempo ou no próximo compasso (mantém tudo sincronizado).");
    ImGui::SameLine();
    if (ImGui::Button("Parar todas as células")) {
        for (auto& t : proj_->tracks) if (t->playingCell.load() >= 0) { t->queuedCell = -2; t->cellPendingBeat = -1; }
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Cena")) { proj_->scenes = std::min(64, proj_->scenes + 1); commit("cena"); }
    ImGui::SameLine();
    ImGui::TextDisabled("Clique numa célula para tocar/parar • duplo clique edita • botão direito: opções");
    std::vector<Track*> cols;
    for (auto& t : proj_->tracks) if (!t->isBus() && !t->isStack()) cols.push_back(t.get());
    for (auto* t : cols) if ((int)t->cells.size() < proj_->scenes) t->cells.resize(proj_->scenes, Region());
    ImGui::BeginChild("livegrid", ImVec2(w, ImGui::GetContentRegionAvail().y), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float cw = 128 * sc, ch = 50 * sc, sceneW = 96 * sc, hdrH = 26 * sc;
    ImVec2 o = ImGui::GetCursorScreenPos();
    double pos = engine_.position();
    bool blink = std::fmod(ImGui::GetTime(), 0.5) < 0.25;
    // cabeçalhos das colunas
    for (size_t c = 0; c < cols.size(); ++c) {
        Track& t = *cols[c];
        ImVec2 a(o.x + c * (cw + 4), o.y);
        dl->AddRectFilled(a, ImVec2(a.x + cw, a.y + hdrH), t.id == selTrackId_ ? IM_COL32(48, 58, 72, 255) : IM_COL32(36, 40, 50, 255), 3);
        dl->AddRectFilled(a, ImVec2(a.x + cw, a.y + 3), trackColor(t), 2);
        dl->PushClipRect(a, ImVec2(a.x + cw - 4, a.y + hdrH), true);
        dl->AddText(ImVec2(a.x + 6, a.y + 6), IM_COL32(220, 224, 230, 255), t.name.c_str());
        dl->PopClipRect();
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(t.id);
        if (ImGui::InvisibleButton("##colh", ImVec2(cw, hdrH))) { selTrackId_ = t.id; engine_.liveTrack = t.id; }
        ImGui::PopID();
    }
    // células
    bool openCellMenu = false;
    for (int sIdx = 0; sIdx < proj_->scenes; ++sIdx) {
        float y = o.y + hdrH + 6 + sIdx * (ch + 4);
        for (size_t c = 0; c < cols.size(); ++c) {
            Track& t = *cols[c];
            ImVec2 a(o.x + c * (cw + 4), y), b(a.x + cw, y + ch);
            Region* r = t.cell(sIdx);
            bool playingHere = t.playingCell.load() == sIdx;
            bool queuedHere = t.queuedCell.load() == sIdx;
            bool stopQueued = playingHere && t.queuedCell.load() == -2;
            if (!r) {
                dl->AddRectFilled(a, b, IM_COL32(30, 33, 41, 255), 4);
                dl->AddRect(a, b, IM_COL32(48, 53, 64, 255), 4);
                ImVec2 ts = ImGui::CalcTextSize("+");
                dl->AddText(ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f), IM_COL32(80, 86, 98, 255), "+");
            } else {
                ImU32 col = regionColor(*r, t, playingHere ? 0.95f : 0.55f);
                dl->AddRectFilled(a, b, col, 4);
                if (playingHere && engine_.isPlaying()) {
                    double len = std::max(0.25, r->length);
                    double prog = std::fmod(std::max(0.0, pos - t.cellStartBeat), len) / len;
                    dl->AddRectFilled(ImVec2(a.x, b.y - 5), ImVec2(a.x + (float)(cw * prog), b.y), IM_COL32(255, 255, 255, 200), 2);
                }
                // miniatura do conteúdo
                if (r->midi && !r->notes.empty()) {
                    int lo = 127, hi = 0;
                    for (auto& n : r->notes) { lo = std::min(lo, n.pitch); hi = std::max(hi, n.pitch); }
                    float nh = std::max(1.f, (ch - 22) / std::max(1, hi - lo + 1));
                    for (auto& n : r->notes) {
                        float x0 = a.x + 4 + (float)(n.start / r->length) * (cw - 8);
                        float x1 = a.x + 4 + (float)(std::min(n.start + n.length, r->length) / r->length) * (cw - 8);
                        float yy = b.y - 8 - (n.pitch - lo + 1) * nh;
                        dl->AddRectFilled(ImVec2(x0, yy), ImVec2(std::max(x0 + 1.5f, x1), yy + std::max(1.f, nh - 0.5f)), IM_COL32(15, 18, 24, 200));
                    }
                }
                dl->PushClipRect(a, ImVec2(b.x - 4, b.y), true);
                dl->AddText(ImVec2(a.x + 18, a.y + 4), IM_COL32(12, 14, 18, 255), r->name.c_str());
                dl->PopClipRect();
                // ícone de estado
                ImVec2 ic(a.x + 9, a.y + 11);
                if (playingHere && !stopQueued) dl->AddTriangleFilled(ImVec2(ic.x - 4, ic.y - 5), ImVec2(ic.x - 4, ic.y + 5), ImVec2(ic.x + 5, ic.y), IM_COL32(20, 90, 40, 255));
                else if (queuedHere || stopQueued) { if (blink) dl->AddCircleFilled(ic, 5, IM_COL32(20, 20, 20, 220)); }
                else dl->AddTriangle(ImVec2(ic.x - 4, ic.y - 5), ImVec2(ic.x - 4, ic.y + 5), ImVec2(ic.x + 5, ic.y), IM_COL32(20, 20, 20, 200));
            }
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(t.id * 1000 + sIdx);
            bool clicked = ImGui::InvisibleButton("##cell", ImVec2(cw, ch));
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0) && r) {
                editRegionId_ = r->id;
                selTrackId_ = t.id;
                engine_.liveTrack = t.id;
                showBottom_ = true;
                bottomTab_ = 0;
                rollScrollToNotes_ = true;
            } else if (clicked && r) {
                launchCell(t, sIdx);
                selTrackId_ = t.id;
                engine_.liveTrack = t.id;
            } else if (clicked && !r && t.playingCell.load() >= 0) {
                t.queuedCell = -2;   // clicar numa célula vazia para a coluna
                t.cellPendingBeat = -1;
            }
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(1)) { cellMenuTrack_ = t.id; cellMenuScene_ = sIdx; openCellMenu = true; }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SN_FILE")) {
                    std::string path((const char*)pl->Data);
                    if (t.type == TrackType::Audio)
                        if (auto smp = loadSample(path)) {
                            Region nr;
                            nr.id = proj_->newId();
                            nr.midi = false;
                            nr.name = fs::path(path).stem().string();
                            nr.samplePath = path;
                            nr.sample = smp;
                            TempoEstimate te = detectTempo(*smp);
                            if (te.confidence > 0.25) { nr.sourceBpm = te.bpm; nr.followTempo = true; }
                            nr.length = audioMaxBeats(nr);
                            double bl = proj_->barLengthAt(0);
                            nr.length = std::max(bl, std::round(nr.length / bl) * bl);
                            { std::lock_guard<std::mutex> lk(engine_.mtx); t.cells[sIdx] = nr; }
                            scheduleRender(t.cells[sIdx]);
                            commit("célula de áudio");
                        }
                }
                ImGui::EndDragDropTarget();
            }
            help("Célula da grade ao vivo: clique para tocar ou parar (entra no tempo certo); duplo clique abre no editor; botão direito cria, copia ou remove; arraste um arquivo de áudio para cá.");
            ImGui::PopID();
        }
        // lançador de cena
        ImVec2 a(o.x + cols.size() * (cw + 4) + 8, y);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(5000 + sIdx);
        char lbl[32];
        snprintf(lbl, sizeof lbl, "▶ Cena %d", sIdx + 1);
        if (ImGui::Button(lbl, ImVec2(sceneW, ch))) launchScene(sIdx);
        help("Toca todas as células desta linha ao mesmo tempo (e para as colunas vazias).");
        if (ImGui::BeginPopupContextItem("scenectx")) {
            if (ImGui::MenuItem("Copiar cena para o arranjo no cursor")) {
                double at = snapBeat(engine_.position());
                std::lock_guard<std::mutex> lk(engine_.mtx);
                for (auto* t : cols)
                    if (Region* r = t->cell(sIdx)) { Region c = *r; c.id = proj_->newId(); c.start = at; t->regions.push_back(c); }
                commit("cena para o arranjo");
            }
            if (ImGui::MenuItem("Remover cena")) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                for (auto* t : cols) if ((int)t->cells.size() > sIdx) { t->cells.erase(t->cells.begin() + sIdx); if (t->playingCell.load() == sIdx) t->playingCell = -1; }
                proj_->scenes = std::max(1, proj_->scenes - 1);
                commit("remover cena");
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    // menu de contexto da célula
    if (openCellMenu) ImGui::OpenPopup("cellctx");
    if (ImGui::BeginPopup("cellctx")) {
        Track* t = proj_->findTrack(cellMenuTrack_);
        int sIdx = cellMenuScene_;
        if (t && sIdx >= 0 && sIdx < (int)t->cells.size()) {
            Region* r = t->cell(sIdx);
            auto setCell = [&](Region nr) {
                { std::lock_guard<std::mutex> lk(engine_.mtx); t->cells[sIdx] = nr; }
                commit("célula");
            };
            double bl = proj_->barLengthAt(0);
            if (!r && t->type == TrackType::Instrument) {
                if (ImGui::MenuItem("Nova célula MIDI vazia (1 compasso)")) { Region nr; nr.id = proj_->newId(); nr.name = t->name; nr.length = bl; setCell(nr); }
                if (ImGui::BeginMenu("Baterista virtual")) {
                    for (int g = 0; g < (int)drummerGenres().size(); ++g)
                        if (ImGui::MenuItem(drummerGenres()[g].c_str())) {
                            Region nr; nr.id = proj_->newId(); nr.gen = 1; nr.dp.genre = g; nr.dp.fills = 0.3f; nr.length = bl * 2;
                            nr.dp.seed = (int)(SDL_GetTicks() % 9973) + 1; nr.name = drummerGenres()[g];
                            regenerateRegion(nr, *proj_); setCell(nr);
                        }
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu("Músico de sessão")) {
                    for (int st = 0; st < (int)sessionStyles().size(); ++st)
                        if (ImGui::MenuItem(sessionStyles()[st].c_str())) {
                            Region nr; nr.id = proj_->newId(); nr.gen = 2; nr.sp.style = st; nr.sp.beatsPerChord = bl; nr.length = bl * 4;
                            nr.sp.seed = (int)(SDL_GetTicks() % 9973) + 1; nr.name = sessionStyles()[st];
                            regenerateRegion(nr, *proj_); setCell(nr);
                        }
                    ImGui::EndMenu();
                }
            }
            if (!r) {
                Region* selR = selRegions_.size() == 1 ? proj_->findRegion(*selRegions_.begin()) : nullptr;
                bool compatible = selR && selR->midi == (t->type == TrackType::Instrument);
                if (ImGui::MenuItem("Copiar a região selecionada do arranjo", nullptr, false, compatible)) { Region nr = *selR; nr.id = proj_->newId(); nr.start = 0; setCell(nr); }
                if (t->type == TrackType::Audio) ImGui::TextDisabled("Arraste um arquivo de áudio do navegador para a célula.");
            } else {
                if (ImGui::MenuItem("Editar")) { editRegionId_ = r->id; showBottom_ = true; bottomTab_ = 0; rollScrollToNotes_ = true; }
                float len = (float)(r->length / bl);
                ImGui::SetNextItemWidth(120);
                if (ImGui::DragFloat("Compassos", &len, 0.05f, 0.25f, 64, "%.2f")) { r->length = std::max(0.25, (double)len * bl); }
                if (ImGui::IsItemDeactivatedAfterEdit()) { if (r->gen) regenerateRegion(*r, *proj_); commit("tamanho da célula"); }
                if (sIdx + 1 < (int)t->cells.size() && ImGui::MenuItem("Duplicar na cena seguinte")) { Region nr = *r; nr.id = proj_->newId(); { std::lock_guard<std::mutex> lk(engine_.mtx); t->cells[sIdx + 1] = nr; } commit("duplicar célula"); }
                if (ImGui::MenuItem("Copiar para o arranjo no cursor")) {
                    Region nr = *r; nr.id = proj_->newId(); nr.start = snapBeat(engine_.position());
                    { std::lock_guard<std::mutex> lk(engine_.mtx); t->regions.push_back(nr); }
                    commit("célula para o arranjo");
                }
                if (ImGui::MenuItem("Remover célula")) {
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    if (t->playingCell.load() == sIdx) t->playingCell = -1;
                    if (editRegionId_ == r->id) editRegionId_ = -1;
                    t->cells[sIdx] = Region();
                    commit("remover célula");
                }
            }
        }
        ImGui::EndPopup();
    }
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + hdrH + 6 + proj_->scenes * (ch + 4)));
    ImGui::Dummy(ImVec2(cols.size() * (cw + 4) + sceneW + 12, 4));
    (void)io;
    ImGui::EndChild();
}


// ===========================================================================
// Partitura (pauta dupla) a partir das notas MIDI
namespace {
struct Spelled {
    int step;     // passo diatônico absoluto (C4 = 28)
    int acc;      // -1 bemol, 0 natural, +1 sustenido
};

// armadura: número de sustenidos (+) ou bemóis (-) da tonalidade
int keyFifths(int root, bool minor) {
    static const int majorFifths[12] = {0, -5, 2, -3, 4, -1, 6, 1, -4, 3, -2, 5};
    int r = minor ? (root + 3) % 12 : root;   // relativa maior
    return majorFifths[r];
}

Spelled spell(int pitch, int fifths) {
    static const int naturalPc[7] = {0, 2, 4, 5, 7, 9, 11};
    int pc = pitch % 12, oct = pitch / 12 - 1;
    // notas alteradas pela armadura
    static const int sharpOrder[7] = {3, 0, 4, 1, 5, 2, 6};   // F C G D A E B (índices de letra)
    static const int flatOrder[7] = {6, 2, 5, 1, 4, 0, 3};    // B E A D G C F
    int keyAcc[7] = {0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < std::abs(fifths) && i < 7; ++i) keyAcc[fifths > 0 ? sharpOrder[i] : flatOrder[i]] = fifths > 0 ? 1 : -1;
    // tenta grafias com e sem alteração, preferindo a que coincide com a armadura
    for (int l = 0; l < 7; ++l)
        if ((naturalPc[l] + keyAcc[l] + 12) % 12 == pc) return {oct * 7 + l + (naturalPc[l] + keyAcc[l] < 0 ? 7 : 0) + (naturalPc[l] + keyAcc[l] >= 12 ? -7 : 0), keyAcc[l]};   // Dób sobe, Si# desce de oitava
    for (int l = 0; l < 7; ++l)
        if (naturalPc[l] == pc) return {oct * 7 + l, 0};
    if (fifths >= 0) { for (int l = 0; l < 7; ++l) if ((naturalPc[l] + 1) % 12 == pc) return {oct * 7 + l, 1}; }
    for (int l = 0; l < 7; ++l) if ((naturalPc[l] + 11) % 12 == pc) return {oct * 7 + l + (pc == 11 && l == 0 ? 7 : 0), -1};
    return {oct * 7, 0};
}
}  // namespace

void App::drawScore(Region& r, Track& t, float w, float h) {
    ImGuiIO& io = ImGui::GetIO();
    float sc = settings_.uiScale;
    static float zoom = 1.0f;
    ImGui::BeginChild("scorewrap", ImVec2(w, h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    w = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(120 * sc);
    ImGui::SliderFloat("##szoom", &zoom, 0.5f, 3.f, "Zoom %.1fx");
    ImGui::SameLine();
    ImGui::TextDisabled("Clique numa nota para selecionar e ouvir • Del apaga • ↑/↓ transpõe • as notas são arredondadas a 1/16 para a leitura");
    ImGui::BeginChild("score", ImVec2(w, ImGui::GetContentRegionAvail().y), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 o = ImGui::GetCursorScreenPos();
    float gap = 8.f * sc * zoom;               // distância entre linhas da pauta
    float ppb = 64.f * sc * zoom;              // pixels por tempo
    float left = 110.f * sc;
    float trebleTop = o.y + 5 * gap, bassTop = trebleTop + 11 * gap;
    float totalW = left + (float)r.length * ppb + 40;
    ImU32 ink = IM_COL32(225, 228, 234, 255), dim = IM_COL32(130, 136, 148, 255);
    // fundo claro opcional? mantemos o tema escuro: tinta clara
    for (int k = 0; k < 5; ++k) {
        dl->AddLine(ImVec2(o.x, trebleTop + k * gap), ImVec2(o.x + totalW, trebleTop + k * gap), dim);
        dl->AddLine(ImVec2(o.x, bassTop + k * gap), ImVec2(o.x + totalW, bassTop + k * gap), dim);
    }
    dl->AddLine(ImVec2(o.x, trebleTop), ImVec2(o.x, bassTop + 4 * gap), ink, 2);
    // claves (desenho simplificado)
    {
        float cx = o.x + 14 * sc;
        // clave de sol: espiral em torno da 2ª linha
        float y2 = trebleTop + 3 * gap;
        dl->PathClear();
        for (int i = 0; i <= 40; ++i) {
            float a = i / 40.f * 4.4f * (float)PI;
            float rr = gap * (0.25f + i / 40.f * 1.05f);
            dl->PathLineTo(ImVec2(cx + std::cos(a) * rr * 0.8f, y2 + std::sin(a) * rr));
        }
        dl->PathStroke(ink, 0, 1.6f);
        dl->AddLine(ImVec2(cx + gap * 0.5f, trebleTop - 1.5f * gap), ImVec2(cx + gap * 0.2f, trebleTop + 5.2f * gap), ink, 1.6f);
        dl->AddCircleFilled(ImVec2(cx - gap * 0.1f, trebleTop + 5.2f * gap), gap * 0.3f, ink);
        // clave de fá: curva + dois pontos ao redor da 4ª linha
        float y4 = bassTop + gap;
        dl->AddCircleFilled(ImVec2(cx - gap * 0.4f, y4), gap * 0.35f, ink);
        dl->AddBezierCubic(ImVec2(cx - gap * 0.4f, y4), ImVec2(cx + gap * 0.8f, y4 - gap * 1.4f), ImVec2(cx + gap * 1.8f, y4 + gap * 0.2f),
                           ImVec2(cx - gap * 0.6f, y4 + gap * 2.6f), ink, 1.8f);
        dl->AddCircleFilled(ImVec2(cx + gap * 1.7f, y4 - gap * 0.5f), gap * 0.17f, ink);
        dl->AddCircleFilled(ImVec2(cx + gap * 1.7f, y4 + gap * 0.5f), gap * 0.17f, ink);
    }
    int fifths = keyFifths(proj_->keyRoot, proj_->keyMinor);
    // posição vertical de um passo diatônico (sol: E4=30 na 1ª linha; fá: G2=18 na 1ª linha)
    auto yTreble = [&](int step) { return trebleTop + 4 * gap - (step - 30) * gap * 0.5f; };
    auto yBass = [&](int step) { return bassTop + 4 * gap - (step - 18) * gap * 0.5f; };
    // armadura
    {
        static const int sharpSteps[7] = {38, 35, 39, 36, 33, 37, 34};   // F5 C5 G5 D5 A4 E5 B4
        static const int flatSteps[7] = {34, 37, 33, 36, 32, 35, 31};    // B4 E5 A4 D5 G4 C5 F4
        float kx = o.x + 38 * sc;
        for (int i = 0; i < std::abs(fifths); ++i) {
            int st = fifths > 0 ? sharpSteps[i] : flatSteps[i];
            const char* sym = fifths > 0 ? "#" : "b";
            dl->AddText(ImVec2(kx + i * 9 * sc, yTreble(st) - 8 * sc), ink, sym);
            dl->AddText(ImVec2(kx + i * 9 * sc, yBass(st - 14) - 8 * sc), ink, sym);
        }
        // fórmula de compasso no início da região
        int bar, num, den;
        double inBar;
        proj_->beatToBar(r.start, bar, inBar, num, den);
        char tn[16], td[16];
        snprintf(tn, sizeof tn, "%d", num);
        snprintf(td, sizeof td, "%d", den);
        float tx = kx + std::abs(fifths) * 9 * sc + 8;
        ImGui::SetWindowFontScale(1.4f * zoom);
        for (float top : {trebleTop, bassTop}) {
            dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(tx, top - 1), ink, tn);
            dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(tx, top + 2 * gap - 1), ink, td);
        }
        ImGui::SetWindowFontScale(1.f);
    }
    auto xOf = [&](double beat) { return o.x + left + (float)(beat * ppb); };
    // barras de compasso
    for (double b = 0; b <= r.length + 1e-6; b += 0.25) {
        int bar, num, den;
        double inBar;
        proj_->beatToBar(r.start + b + 1e-7, bar, inBar, num, den);
        if (inBar < 1e-4 || b + 1e-6 >= r.length) {
            float x = xOf(b) - 6;
            dl->AddLine(ImVec2(x, trebleTop), ImVec2(x, bassTop + 4 * gap), ink, b + 1e-6 >= r.length ? 3.f : 1.2f);
            if (b + 1e-6 < r.length) {
                char nb[16]; snprintf(nb, sizeof nb, "%d", bar + 1);
                dl->AddText(ImVec2(x + 2, trebleTop - 3 * gap), dim, nb);
            }
        }
    }
    // notas
    static const double durs[] = {4, 3, 2, 1.5, 1, 0.75, 0.5, 0.375, 0.25};
    int clicked = -1;
    ImVec2 mp = io.MousePos;
    for (size_t i = 0; i < r.notes.size(); ++i) {
        const Note& n = r.notes[i];
        if (n.start < 0 || n.start >= r.length) continue;
        double qs = std::round(n.start * 4) / 4;
        double ql = 0.25;
        for (double d : durs) if (n.length >= d * 0.85) { ql = d; break; }
        bool treble = n.pitch >= 60;
        Spelled sp = spell(n.pitch, fifths);
        float x = xOf(qs), y = treble ? yTreble(sp.step) : yBass(sp.step);
        float top = treble ? trebleTop : bassTop, bottom = top + 4 * gap;
        // linhas suplementares
        for (float ly = bottom + gap; ly <= y + 0.1f; ly += gap) dl->AddLine(ImVec2(x - gap * 0.9f, ly), ImVec2(x + gap * 0.9f, ly), ink, 1.2f);
        for (float ly = top - gap; ly >= y - 0.1f; ly -= gap) dl->AddLine(ImVec2(x - gap * 0.9f, ly), ImVec2(x + gap * 0.9f, ly), ink, 1.2f);
        ImU32 col = n.sel ? IM_COL32(255, 196, 92, 255) : ink;
        bool hollow = ql >= 2;
        // cabeça da nota (elipse inclinada)
        dl->PathClear();
        for (int k = 0; k < 20; ++k) {
            float a = k / 20.f * (float)TWO_PI;
            float ex = std::cos(a) * gap * 0.62f, ey = std::sin(a) * gap * 0.42f;
            dl->PathLineTo(ImVec2(x + ex * 0.94f - ey * 0.34f, y + ey * 0.94f + ex * 0.34f * 0.6f));
        }
        if (hollow) dl->PathStroke(col, ImDrawFlags_Closed, 1.6f);
        else dl->PathFillConvex(col);
        // haste e colchetes
        if (ql < 4) {
            bool up = y > top + 2 * gap;
            float sx = up ? x + gap * 0.58f : x - gap * 0.58f;
            float ey = up ? y - 3.5f * gap : y + 3.5f * gap;
            dl->AddLine(ImVec2(sx, y), ImVec2(sx, ey), col, 1.4f);
            int flags = ql <= 0.375 ? 2 : (ql <= 0.75 ? 1 : 0);
            for (int f = 0; f < flags; ++f) {
                float fy = ey + (up ? f * gap * 0.8f : -f * gap * 0.8f);
                dl->AddBezierQuadratic(ImVec2(sx, fy), ImVec2(sx + gap * 1.2f, fy + (up ? gap : -gap)), ImVec2(sx + gap * 0.6f, fy + (up ? 2.2f * gap : -2.2f * gap)), col, 1.5f);
            }
        }
        if (ql == 3 || ql == 1.5 || ql == 0.75 || ql == 0.375) dl->AddCircleFilled(ImVec2(x + gap * 1.1f, y - gap * 0.2f), gap * 0.15f, col);
        // acidente fora da armadura
        Spelled keyOnly = sp;
        int pcNat[7] = {0, 2, 4, 5, 7, 9, 11};
        int l = ((sp.step % 7) + 7) % 7;
        int natural = pcNat[l];
        int written = (n.pitch % 12 - natural + 12) % 12;
        int accShown = written == 1 ? 1 : (written == 11 ? -1 : 0);
        (void)keyOnly;
        int sharpCount = std::max(0, fifths), flatCount = std::max(0, -fifths);
        static const int sOrd[7] = {3, 0, 4, 1, 5, 2, 6}, fOrd[7] = {6, 2, 5, 1, 4, 0, 3};
        int keyAccL = 0;
        for (int k = 0; k < sharpCount; ++k) if (sOrd[k] == l) keyAccL = 1;
        for (int k = 0; k < flatCount; ++k) if (fOrd[k] == l) keyAccL = -1;
        if (accShown != keyAccL) {
            const char* a = accShown == 1 ? "#" : (accShown == -1 ? "b" : "♮");
            dl->AddText(ImVec2(x - gap * 2.0f, y - 8 * sc), col, a);
        }
        if (std::fabs(mp.x - x) < gap && std::fabs(mp.y - y) < gap * 0.7f && ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0)) clicked = (int)i;
    }
    if (clicked >= 0) {
        if (!io.KeyShift) for (auto& n : r.notes) n.sel = false;
        r.notes[clicked].sel = !r.notes[clicked].sel || !io.KeyShift;
        engine_.sendLive({t.id, 1, (uint8_t)r.notes[clicked].pitch, 100});
        previewNote_ = r.notes[clicked].pitch;
    }
    if (previewNote_ >= 0 && !io.MouseDown[0]) { engine_.sendLive({t.id, 0, (uint8_t)previewNote_, 0}); previewNote_ = -1; }
    if (ImGui::IsWindowHovered() && !io.WantTextInput) {
        bool sel = false;
        for (auto& n : r.notes) if (n.sel) sel = true;
        if (sel && (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            { std::lock_guard<std::mutex> lk(engine_.mtx); r.notes.erase(std::remove_if(r.notes.begin(), r.notes.end(), [](const Note& n) { return n.sel; }), r.notes.end()); }
            r.gen = 0;
            commit("apagar notas");
        }
        int dp = ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? 1 : (ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? -1 : 0);
        if (dp && sel) {
            { std::lock_guard<std::mutex> lk(engine_.mtx); for (auto& n : r.notes) if (n.sel) n.pitch = clampv(n.pitch + dp, 0, 127); }
            r.gen = 0;
            commit("transpor");
        }
    }
    // cursor de reprodução
    double ph = engine_.position() - r.start;
    if (ph >= 0 && ph <= r.length) dl->AddLine(ImVec2(xOf(ph), trebleTop - 2 * gap), ImVec2(xOf(ph), bassTop + 6 * gap), IM_COL32(255, 255, 255, 150), 1.5f);
    ImGui::Dummy(ImVec2(totalW, bassTop + 8 * gap - o.y));
    ImGui::EndChild();
    ImGui::EndChild();
}

// ===========================================================================
// Comping de takes: arraste sobre um take para usar aquele trecho
void App::drawCompEditor(Region& r, Track& t, float w, float h) {
    (void)t;
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (ImGui::Button("Limpar comp (usar só o take ativo)")) {
        { std::lock_guard<std::mutex> lk(engine_.mtx); r.comp.clear(); buildComp(r); r.rendered.reset(); r.renderedKey.clear(); }
        scheduleRender(r);
        commit("limpar comp");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Arraste sobre o trecho bom de cada take • os trechos claros formam o resultado • transições suaves automáticas");
    int nt = (int)r.takes.size();
    double dur = 0;
    for (auto& tk : r.takes) if (tk.sample) dur = std::max(dur, tk.sample->durationSec());
    if (dur <= 0) return;
    ImVec2 o = ImGui::GetCursorScreenPos();
    float W = w - 70, H = ImGui::GetContentRegionAvail().y - 4;
    float laneH = std::min(70.f * settings_.uiScale, H / nt);
    auto xOf = [&](double sec) { return o.x + 66 + (float)(sec / dur) * W; };
    auto secOf = [&](float x) { return clampv((double)(x - o.x - 66) / W * dur, 0.0, dur); };
    // take escolhido para cada pixel
    auto takeAt = [&](double sec) {
        int k = clampv(r.activeTake, 0, nt - 1);
        for (auto& c : r.comp) if (sec >= c.start && sec < c.end) k = c.take;
        return k;
    };
    for (int k = 0; k < nt; ++k) {
        float y0 = o.y + k * laneH, y1 = y0 + laneH - 3;
        dl->AddRectFilled(ImVec2(o.x, y0), ImVec2(o.x + 62, y1), IM_COL32(36, 40, 50, 255), 3);
        char lbl[24];
        snprintf(lbl, sizeof lbl, "Take %d", k + 1);
        dl->AddText(ImVec2(o.x + 6, y0 + 4), IM_COL32(210, 214, 220, 255), lbl);
        ImGui::SetCursorScreenPos(ImVec2(o.x, y0 + laneH * 0.5f));
        ImGui::PushID(k);
        if (ImGui::SmallButton("ouvir")) engine_.preview(r.takes[k].sample);
        ImGui::PopID();
        dl->AddRectFilled(ImVec2(o.x + 66, y0), ImVec2(o.x + 66 + W, y1), IM_COL32(22, 25, 31, 255), 3);
        const auto& smp = r.takes[k].sample;
        if (!smp) continue;
        size_t nb = smp->peaks.size() / 2;
        float mid = (y0 + y1) * 0.5f, amp = (y1 - y0) * 0.45f;
        for (int x = 0; x < (int)W; ++x) {
            double sec = (double)x / W * dur;
            bool on = takeAt(sec) == k;
            size_t b0 = (size_t)(sec * smp->sampleRate / Sample::PEAK_BLOCK), b1 = (size_t)((double)(x + 1) / W * dur * smp->sampleRate / Sample::PEAK_BLOCK);
            b1 = std::max(b0 + 1, b1);
            float mn = 0, mx = 0;
            for (size_t q = b0; q < b1 && q < nb; ++q) { mn = std::min(mn, smp->peaks[q * 2]); mx = std::max(mx, smp->peaks[q * 2 + 1]); }
            ImU32 c = on ? IM_COL32(110, 230, 200, 255) : IM_COL32(70, 80, 92, 255);
            if (on) dl->AddLine(ImVec2(o.x + 66 + x, y0), ImVec2(o.x + 66 + x, y1), IM_COL32(64, 196, 186, 40));
            dl->AddLine(ImVec2(o.x + 66 + x, mid - mx * amp), ImVec2(o.x + 66 + x, mid - mn * amp + 1), c);
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(o.x + 66, o.y));
    ImGui::InvisibleButton("##comp", ImVec2(std::max(1.f, W), laneH * nt));
    if (ImGui::IsItemActivated()) {
        compDragTake_ = clampv((int)((io.MousePos.y - o.y) / laneH), 0, nt - 1);
        compDragA_ = secOf(io.MousePos.x);
    }
    if (ImGui::IsItemActive() && compDragTake_ >= 0) {
        float y0 = o.y + compDragTake_ * laneH;
        dl->AddRectFilled(ImVec2(xOf(std::min(compDragA_, secOf(io.MousePos.x))), y0), ImVec2(xOf(std::max(compDragA_, secOf(io.MousePos.x))), y0 + laneH - 3),
                          IM_COL32(255, 196, 92, 70));
    }
    if (ImGui::IsItemDeactivated() && compDragTake_ >= 0) {
        double a = std::min(compDragA_, secOf(io.MousePos.x)), b = std::max(compDragA_, secOf(io.MousePos.x));
        if (b - a < 0.02) {   // clique simples: usa o take inteiro a partir do trecho clicado até a próxima troca
            a = 0; b = 0;
            for (auto& c : r.comp) if (compDragA_ >= c.start && compDragA_ < c.end) { a = c.start; b = c.end; }
            if (b <= a) { a = 0; b = dur; }
        }
        std::vector<Region::CompSeg> nc;
        for (auto& c : r.comp) {
            if (c.end <= a || c.start >= b) { nc.push_back(c); continue; }
            if (c.start < a) nc.push_back({c.start, a, c.take});
            if (c.end > b) nc.push_back({b, c.end, c.take});
        }
        nc.push_back({a, b, compDragTake_});
        std::sort(nc.begin(), nc.end(), [](const Region::CompSeg& x, const Region::CompSeg& y) { return x.start < y.start; });
        std::vector<Region::CompSeg> merged;
        for (auto& c : nc) {
            if (!merged.empty() && merged.back().take == c.take && std::fabs(merged.back().end - c.start) < 1e-6) merged.back().end = c.end;
            else merged.push_back(c);
        }
        {
            std::lock_guard<std::mutex> lk(engine_.mtx);
            r.comp = merged;
            buildComp(r);
            r.rendered.reset();
            r.renderedKey.clear();
        }
        scheduleRender(r);
        compDragTake_ = -1;
        commit("comping");
    }
    help("Arraste horizontalmente sobre um take para escolher aquele trecho. O resultado (em destaque) é o que toca na região.");
}

// ===========================================================================
// Flex pitch: notas detectadas, arrastáveis
void App::drawFlexPitch(Region& r, Track& t, float w, float h) {
    (void)t; (void)h;
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!r.sample) { ImGui::TextDisabled("Sem áudio."); return; }
    auto analyze = [&]() {
        auto notes = detectPitchNotes(*r.sample);
        std::vector<Region::PitchNote> pn;
        for (auto& n : notes) pn.push_back({n.start, n.end, n.midi, 0.f});
        { std::lock_guard<std::mutex> lk(engine_.mtx); r.pitchNotes = pn; }
        pitchCurves_[r.id] = notes;
        scheduleRender(r);
        commit("analisar afinação");
        setStatus(std::to_string(pn.size()) + " notas detectadas. Arraste-as para cima/baixo ou use 'Corrigir para a escala'.");
    };
    if (ImGui::Button(r.pitchNotes.empty() ? "Analisar afinação" : "Analisar novamente")) analyze();
    help("Detecta as notas de uma gravação de uma voz ou instrumento solo (uma nota por vez).");
    if (!r.pitchNotes.empty()) {
        auto correct = [&](float amount) {
            int scale = proj_->keyMinor ? 1 : 0;
            {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                for (auto& p : r.pitchNotes) {
                    int target = snapToScale((int)std::lround(p.midi), proj_->keyRoot, scale, 0);
                    p.shift = (target - p.midi) * amount;
                }
            }
            scheduleRender(r);
            commit("corrigir afinação");
        };
        ImGui::SameLine();
        if (ImGui::Button("Corrigir para a escala")) correct(1.f);
        help("Leva cada nota para a nota mais próxima da escala do projeto (tonalidade no visor superior).");
        ImGui::SameLine();
        if (ImGui::Button("Corrigir 50%")) correct(0.5f);
        ImGui::SameLine();
        if (ImGui::Button("Zerar correções")) {
            { std::lock_guard<std::mutex> lk(engine_.mtx); for (auto& p : r.pitchNotes) p.shift = 0; }
            scheduleRender(r);
            commit("zerar afinação");
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Arraste uma nota (Alt = ajuste fino em cents) • botão direito volta ao original");
        if (!renderJobs_.empty()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.92f, 0.77f, 0.31f, 1), "processando…"); }
    }
    if (r.pitchNotes.empty()) { ImGui::TextDisabled("Clique em 'Analisar afinação' para começar."); return; }
    float lo = 127, hi = 0;
    for (auto& p : r.pitchNotes) { lo = std::min(lo, p.midi + std::min(0.f, p.shift)); hi = std::max(hi, p.midi + std::max(0.f, p.shift)); }
    int ilo = (int)std::floor(lo) - 3, ihi = (int)std::ceil(hi) + 3;
    double dur = r.sample->durationSec();
    ImVec2 o = ImGui::GetCursorScreenPos();
    float keyW = 46, W = w - keyW - 8, H = ImGui::GetContentRegionAvail().y - 4;
    float rowH = H / std::max(1, ihi - ilo + 1);
    auto yOf = [&](float m) { return o.y + (ihi - m + 0.5f) * rowH; };
    auto xOf = [&](double sec) { return o.x + keyW + (float)(sec / dur) * W; };
    for (int m = ilo; m <= ihi; ++m) {
        float y = yOf((float)m) - rowH * 0.5f;
        int k = ((m % 12) + 12) % 12;
        bool blk = k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
        bool inS = true;
        {
            const auto& iv = scaleIntervals(proj_->keyMinor ? 1 : 0);
            int d = ((m - proj_->keyRoot) % 12 + 12) % 12;
            inS = std::find(iv.begin(), iv.end(), d) != iv.end();
        }
        dl->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + keyW - 2, y + rowH - 1), blk ? IM_COL32(30, 32, 38, 255) : IM_COL32(220, 222, 226, 255));
        if (rowH > 11) dl->AddText(ImVec2(o.x + 2, y + (rowH - ImGui::GetFontSize()) * 0.5f), blk ? IM_COL32(200, 200, 210, 255) : IM_COL32(40, 40, 50, 255), noteName(m).c_str());
        dl->AddRectFilled(ImVec2(o.x + keyW, y), ImVec2(o.x + keyW + W, y + rowH), inS ? IM_COL32(34, 38, 46, 255) : IM_COL32(24, 26, 32, 255));
    }
    // forma de onda ao fundo
    {
        size_t nb = r.sample->peaks.size() / 2;
        float mid = o.y + H * 0.5f;
        for (int x = 0; x < (int)W; x += 2) {
            size_t b = (size_t)((double)x / W * nb);
            if (b >= nb) break;
            dl->AddLine(ImVec2(o.x + keyW + x, mid - r.sample->peaks[b * 2 + 1] * H * 0.4f), ImVec2(o.x + keyW + x, mid - r.sample->peaks[b * 2] * H * 0.4f), IM_COL32(60, 66, 78, 120));
        }
    }
    auto curvesIt = pitchCurves_.find(r.id);
    ImGui::SetCursorScreenPos(ImVec2(o.x + keyW, o.y));
    ImGui::InvisibleButton("##fp", ImVec2(std::max(1.f, W), H));
    bool hov = ImGui::IsItemHovered();
    int hoverIdx = -1;
    for (size_t i = 0; i < r.pitchNotes.size(); ++i) {
        auto& p = r.pitchNotes[i];
        float x0 = xOf(p.start), x1 = xOf(p.end);
        float yOrig = yOf(p.midi), yNew = yOf(p.midi + p.shift);
        // curva original (vibrato) deslocada pela correção
        if (curvesIt != pitchCurves_.end() && i < curvesIt->second.size() && curvesIt->second[i].curve.size() > 1) {
            const auto& cv = curvesIt->second[i].curve;
            for (size_t k = 1; k < cv.size(); ++k) {
                float xa = x0 + (x1 - x0) * (k - 1) / (cv.size() - 1), xb = x0 + (x1 - x0) * k / (cv.size() - 1);
                dl->AddLine(ImVec2(xa, yOf(cv[k - 1] + p.shift)), ImVec2(xb, yOf(cv[k] + p.shift)), IM_COL32(255, 255, 255, 120), 1.2f);
            }
        }
        if (std::fabs(p.shift) > 1e-3) dl->AddRect(ImVec2(x0, yOrig - rowH * 0.35f), ImVec2(x1, yOrig + rowH * 0.35f), IM_COL32(150, 150, 160, 140), 4);
        bool hv = hov && io.MousePos.x >= x0 && io.MousePos.x <= x1 && std::fabs(io.MousePos.y - yNew) < rowH * 0.5f + 3;
        if (hv) hoverIdx = (int)i;
        ImU32 c = (pitchDragIdx_ == (int)i || hv) ? IM_COL32(255, 196, 92, 230) : IM_COL32(64, 196, 186, 210);
        dl->AddRectFilled(ImVec2(x0, yNew - rowH * 0.38f), ImVec2(std::max(x0 + 3, x1), yNew + rowH * 0.38f), c, 5);
        float cents = (p.midi + p.shift - std::round(p.midi + p.shift)) * 100;
        if (x1 - x0 > 40 && rowH > 10) {
            char lb[32];
            snprintf(lb, sizeof lb, "%s %+.0f", noteName((int)std::lround(p.midi + p.shift)).c_str(), cents);
            dl->AddText(ImVec2(x0 + 3, yNew - ImGui::GetFontSize() * 0.5f), IM_COL32(12, 14, 18, 255), lb);
        }
    }
    if (ImGui::IsItemActivated() && hoverIdx >= 0) { pitchDragIdx_ = hoverIdx; pitchDragOrig_ = r.pitchNotes[hoverIdx].shift; }
    if (ImGui::IsItemActive() && pitchDragIdx_ >= 0 && pitchDragIdx_ < (int)r.pitchNotes.size()) {
        auto& p = r.pitchNotes[pitchDragIdx_];
        float d = -ImGui::GetMouseDragDelta(0).y / rowH;
        float ns = pitchDragOrig_ + d;
        if (!io.KeyAlt) ns = std::round(p.midi + ns) - p.midi;   // encaixa em semitons
        p.shift = clampv(ns, -12.f, 12.f);
        ImGui::SetTooltip("%s  (%+.2f st)", noteName((int)std::lround(p.midi + p.shift)).c_str(), p.shift);
    }
    if (ImGui::IsItemDeactivated() && pitchDragIdx_ >= 0) {
        pitchDragIdx_ = -1;
        scheduleRender(r);
        commit("flex pitch");
    }
    if (hov && hoverIdx >= 0 && ImGui::IsMouseClicked(1)) {
        { std::lock_guard<std::mutex> lk(engine_.mtx); r.pitchNotes[hoverIdx].shift = 0; }
        scheduleRender(r);
        commit("flex pitch");
    }
    double ph = proj_->beatToSec(engine_.position()) - proj_->beatToSec(r.start) + r.offsetSec;
    if (ph >= 0 && ph <= dur) dl->AddLine(ImVec2(xOf(ph), o.y), ImVec2(xOf(ph), o.y + H), IM_COL32(255, 255, 255, 180), 1.5f);
}

}  // namespace sn
