// Sinusoïdale — recursos da versão 1.1: flex de áudio, automação genérica, efeitos MIDI,
// masterização assistida, medidor de loudness, bateria de amostras, modelos e ajuda rápida
#include <SDL.h>
#include <filesystem>
#include "app.h"
#include "imgui_internal.h"

namespace sn {
namespace fs = std::filesystem;

// ===========================================================================
// Flex: time-stretch e transposição em segundo plano
double App::audioMaxBeats(const Region& r) const {
    if (!r.sample) return r.length;
    double sec = r.sample->durationSec() * regionTimeRatio(r, proj_->tempoAt(r.start)) - r.offsetSec;
    return std::max(0.0625, proj_->beatsForDuration(r.start, sec));
}

void App::scheduleRender(Region& r) {
    if (r.midi || !r.sample) return;
    std::string key = regionRenderKey(r, proj_->tempoAt(r.start));
    if (key == r.renderedKey && (key.empty() || r.rendered)) return;
    if (key.empty()) {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        r.rendered.reset();
        r.renderedKey.clear();
        return;
    }
    auto c = renderCache_.find(key);
    if (c != renderCache_.end()) {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        r.rendered = c->second;
        r.renderedKey = key;
        return;
    }
    for (auto& j : renderJobs_) if (j.regionId == r.id && j.key == key) return;
    auto src = r.sample;
    double ratio = regionTimeRatio(r, proj_->tempoAt(r.start));
    float tr = r.transpose;
    std::vector<PitchShiftSeg> segs;
    for (auto& p : r.pitchNotes) if (std::fabs(p.shift) > 1e-3) segs.push_back({p.start, p.end, p.shift});
    RenderJob job;
    job.regionId = r.id;
    job.key = key;
    job.fut = std::async(std::launch::async, [src, ratio, tr, key, segs]() {
        auto s = std::make_shared<Sample>();
        s->path = key;
        s->sampleRate = src->sampleRate;
        std::vector<float> pitched;
        const float* in = src->data.data();
        if (!segs.empty()) { pitched = applyPitchShifts(*src, segs); in = pitched.data(); }
        s->data = stretchAndShift(in, src->frames, src->sampleRate, ratio, tr);
        s->frames = s->data.size() / 2;
        s->buildPeaks();
        return s;
    });
    renderJobs_.push_back(std::move(job));
}

void App::refreshFlex() {
    for (auto& t : proj_->tracks) {
        for (auto& r : t->regions) scheduleRender(r);
        for (auto& r : t->cells) if (r.id) scheduleRender(r);
    }
}

void App::pollRenderJobs() {
    for (auto it = renderJobs_.begin(); it != renderJobs_.end();) {
        if (it->fut.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++it; continue; }
        auto s = it->fut.get();
        if (renderCache_.size() > 24) renderCache_.erase(renderCache_.begin());
        renderCache_[it->key] = s;
        Region* r = proj_->findRegion(it->regionId);
        if (r && regionRenderKey(*r, proj_->tempoAt(r->start)) == it->key) {
            std::lock_guard<std::mutex> lk(engine_.mtx);
            r->rendered = s;
            r->renderedKey = it->key;
        }
        // outras regiões com a mesma configuração aproveitam o resultado
        for (auto& t : proj_->tracks)
            for (auto& x : t->regions)
                if (!x.midi && x.renderedKey != it->key && regionRenderKey(x, proj_->tempoAt(x.start)) == it->key) {
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    x.rendered = s;
                    x.renderedKey = it->key;
                }
        it = renderJobs_.erase(it);
    }
}

void App::setRegionStretch(Region& r, double newStretch) {
    newStretch = clampv(newStretch, 0.25, 4.0);
    double oldRatio = regionTimeRatio(r, proj_->tempoAt(r.start));
    double oldLen = r.length;
    r.stretch = newStretch;
    double newRatio = regionTimeRatio(r, proj_->tempoAt(r.start));
    r.offsetSec *= newRatio / oldRatio;
    r.length = std::min(audioMaxBeats(r), oldLen * newRatio / oldRatio);
    scheduleRender(r);
}

// ===========================================================================
// Automação
void App::autoTouch(Track& t, const std::string& target, bool active, float value) {
    if (t.autoMode != 2) return;
    AutoLane* l = t.lane(target, active && engine_.isPlaying());
    if (!l) return;
    l->touching = active;
    if (active && engine_.isPlaying()) {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        recordAutomation(t, target, engine_.position(), value);
        t.showAuto = true;
        for (size_t i = 0; i < t.lanes.size(); ++i) if (t.lanes[i].target == target) t.autoLane = (int)i;
    }
}

void App::drawAutomationTargetMenu(Track& t) {
    auto pick = [&](const std::string& target) {
        t.lane(target, true);
        for (size_t i = 0; i < t.lanes.size(); ++i) if (t.lanes[i].target == target) t.autoLane = (int)i;
        t.showAuto = true;
    };
    if (!t.lanes.empty()) {
        ImGui::SeparatorText("Faixas existentes");
        for (size_t i = 0; i < t.lanes.size(); ++i) {
            LaneInfo li = laneInfo(t, t.lanes[i].target);
            std::string label = (li.valid ? li.name : t.lanes[i].target) + "  (" + std::to_string(t.lanes[i].pts.size()) + " pontos)";
            ImGui::PushID((int)i);
            if (ImGui::MenuItem(label.c_str(), nullptr, (int)i == t.autoLane)) t.autoLane = (int)i;
            ImGui::PopID();
        }
    }
    ImGui::SeparatorText("Adicionar parâmetro");
    if (t.type != TrackType::Master || true) {
        if (ImGui::MenuItem("Volume")) pick("vol");
        if (ImGui::MenuItem(t.chanFormat == 1 ? "Pan esquerdo" : (t.chanFormat == 3 ? "Rotação (±90°)" : "Pan"))) pick("pan");
        if (t.chanFormat == 1 && ImGui::MenuItem("Pan direito")) pick("panR");
        if (t.chanFormat == 2 && t.stereoPan == 1 && ImGui::MenuItem("Largura estéreo")) pick("width");
        if (t.chanFormat == 3) {
            if (ImGui::MenuItem("Azimute (3D)")) pick("az");
            if (ImGui::MenuItem("Elevação (3D)")) pick("el");
            if (ImGui::MenuItem("Distância (3D)")) pick("dist");
            if (ImGui::MenuItem("Abertura (3D)")) pick("spread");
        }
    }
    if (t.type != TrackType::Master && t.type != TrackType::Bus && ImGui::BeginMenu("Envios")) {
        for (int s = 0; s < 4; ++s) {
            std::string n = "Envio " + std::to_string(s + 1);
            if (Track* b = proj_->findTrack(t.sends[s].bus)) n += " (" + b->name + ")";
            if (ImGui::MenuItem(n.c_str())) pick("send:" + std::to_string(s));
        }
        ImGui::EndMenu();
    }
    for (int k = 0; k < (int)t.fx.size(); ++k) {
        ImGui::PushID(k);
        std::string n = std::to_string(k + 1) + ". " + t.fx[k]->name();
        if (ImGui::BeginMenu(n.c_str())) {
            const auto& ps = t.fx[k]->params();
            for (int i = 0; i < (int)ps.size(); ++i)
                if (ImGui::MenuItem(ps[i].name.c_str())) pick("fx:" + std::to_string(k) + ":" + std::to_string(i));
            ImGui::EndMenu();
        }
        ImGui::PopID();
    }
    if (t.inst && ImGui::BeginMenu(t.inst->name().c_str())) {
        const auto& ps = t.inst->params();
        std::string group;
        bool open = true;
        for (int i = 0; i < (int)ps.size(); ++i) {
            if (ps[i].group != group) {
                if (!group.empty() && open) ImGui::EndMenu();
                group = ps[i].group;
                open = ImGui::BeginMenu(group.empty() ? "Parâmetros" : group.c_str());
            }
            if (open && ImGui::MenuItem(ps[i].name.c_str())) pick("inst:" + std::to_string(i));
        }
        if (!group.empty() && open) ImGui::EndMenu();
        ImGui::EndMenu();
    }
}

// ===========================================================================
// Efeitos MIDI
void App::addMidiEffect(Track* t, const std::string& id) {
    if (!t) return;
    auto e = createMidiEffect(id);
    if (!e) return;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        t->midifx.push_back(std::move(e));
    }
    FxWin w{t->id, (int)t->midifx.size() - 1, true};
    w.midi = true;
    fxWins_.push_back(w);
    commit("efeito MIDI");
}

void App::drawMidiEffectMenu(Track* t) {
    for (auto& d : builtinMidiEffects())
        if (ImGui::MenuItem(d.name.c_str())) addMidiEffect(t, d.id);
}

// ===========================================================================
// Masterização assistida
void App::runMasteringAssistant() {
    double end = proj_->endBeat();
    if (end <= 0) { setStatus("O projeto está vazio: não há o que masterizar.", true); return; }
    engine_.stopTransport();
    Track& M = *proj_->master;
    // remove a cadeia anterior do assistente e desativa temporariamente os outros efeitos da saída
    std::vector<bool> oldBypass;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        for (int i = (int)M.fx.size() - 1; i >= 0; --i)
            if (M.fx[i]->tag == "masterassist") { M.fx.erase(M.fx.begin() + i); fxSlotRemoved(M, i); }
        for (auto& e : M.fx) { oldBypass.push_back(e->bypass); e->bypass = true; }
    }
    float oldVol = M.volDb;
    M.volDb = 0;
    std::vector<float> buf;
    engine_.render(0, end, 1.0, buf);
    int sr = (int)engine_.sampleRate();
    masterBefore_ = measureLoudness(buf.data(), buf.size() / 2, sr);
    // perfil tonal de referência (energia relativa por banda, em dB) e caráter escolhido
    double ref[4] = {-3.5, -5.5, -9.0, -17.0};
    static const double charAdj[4][4] = {{0, 0, 0, 0}, {1.0, 0.5, -0.5, -1.5}, {-0.5, -0.5, 1.0, 2.0}, {1.0, -1.0, 0.5, 0.5}};
    for (int b = 0; b < 4; ++b) ref[b] += charAdj[clampv(masterChar_, 0, 3)][b];
    double gains[4];
    for (int b = 0; b < 4; ++b) gains[b] = clampv(ref[b] - masterBefore_.bands[b], -6.0, 6.0) * masterAmount_ * 0.6;
    static const double targets[] = {-14, -9, -16, -18};
    double target = targets[clampv(masterTarget_, 0, 3)];

    auto eq = createEffect("eq");
    eq->tag = "masterassist";
    eq->p[0] = 25;                 // passa-altas
    eq->p[1] = 100; eq->p[2] = (float)gains[0];
    eq->p[3] = 400; eq->p[4] = (float)gains[1]; eq->p[5] = 0.8f;
    eq->p[6] = 2500; eq->p[7] = (float)gains[2]; eq->p[8] = 0.8f;
    eq->p[9] = 8000; eq->p[10] = (float)gains[3];
    auto comp = createEffect("comp");
    comp->tag = "masterassist";
    comp->p[0] = (float)clampv(masterBefore_.integrated + 4.0, -40.0, -6.0);
    comp->p[1] = 1.5f + masterAmount_;
    comp->p[2] = 25; comp->p[3] = 220; comp->p[4] = 8; comp->p[5] = 0;
    auto lim = createEffect("limiter");
    lim->tag = "masterassist";
    lim->p[0] = masterTarget_ == 1 ? -0.5f : -1.0f;
    lim->p[1] = 0;
    lim->p[2] = 60;
    for (auto* e : {eq.get(), comp.get(), lim.get()}) e->prepare(engine_.sampleRate(), MAX_CHUNK);
    Effect* limRaw = lim.get();
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        M.fx.push_back(std::move(eq));
        M.fx.push_back(std::move(comp));
        M.fx.push_back(std::move(lim));
    }
    // duas passadas para acertar o ganho de entrada do limitador no alvo de loudness
    for (int pass = 0; pass < 2; ++pass) {
        engine_.render(0, end, 1.0, buf);
        LoudnessResult r = measureLoudness(buf.data(), buf.size() / 2, sr);
        limRaw->p[1] = clampv(limRaw->p[1] + (float)(target - r.integrated), 0.f, 24.f);
    }
    engine_.render(0, end, 1.0, buf);
    masterAfter_ = measureLoudness(buf.data(), buf.size() / 2, sr);
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        size_t k = 0;
        for (auto& e : M.fx)
            if (e->tag != "masterassist" && k < oldBypass.size()) e->bypass = oldBypass[k++];
    }
    M.volDb = oldVol;
    masterDone_ = true;
    masterAB_ = false;
    commit("masterização assistida");
    char b[160];
    snprintf(b, sizeof b, "Masterização aplicada: %.1f LUFS → %.1f LUFS (alvo %.0f).", masterBefore_.integrated, masterAfter_.integrated, target);
    setStatus(b);
}

void App::drawMasteringWindow() {
    if (!showMastering_) return;
    ImGui::SetNextWindowSize(ImVec2(520 * settings_.uiScale, 0), ImGuiCond_Appearing);
    if (ImGui::Begin("Assistente de masterização", &showMastering_, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("Analisa a mixagem completa e cria na saída principal uma cadeia de EQ, compressor e limitador "
                           "ajustada para o destino escolhido. Você pode comparar antes/depois e ajustar cada efeito depois.");
        const char* tg[] = {"Streaming (-14 LUFS)", "Alto / rádio (-9 LUFS)", "Podcast e voz (-16 LUFS)", "Dinâmico / clássico (-18 LUFS)"};
        ImGui::Combo("Destino", &masterTarget_, tg, 4);
        help("Plataformas de streaming normalizam em torno de -14 LUFS. Valores maiores soam mais altos, mas com menos dinâmica.");
        const char* ch[] = {"Limpo (neutro)", "Quente", "Brilhante", "Com punch"};
        ImGui::Combo("Caráter", &masterChar_, ch, 4);
        ImGui::SliderFloat("Intensidade", &masterAmount_, 0, 1, "%.2f");
        if (ImGui::Button("Analisar e masterizar", ImVec2(220, 0))) runMasteringAssistant();
        if (masterDone_) {
            ImGui::SeparatorText("Resultado");
            if (ImGui::BeginTable("mres", 3, ImGuiTableFlags_BordersInnerV)) {
                ImGui::TableSetupColumn(""); ImGui::TableSetupColumn("Antes"); ImGui::TableSetupColumn("Depois");
                ImGui::TableHeadersRow();
                auto row = [](const char* n, double a, double b, const char* u) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(n);
                    ImGui::TableNextColumn(); ImGui::Text("%.1f %s", a, u);
                    ImGui::TableNextColumn(); ImGui::Text("%.1f %s", b, u);
                };
                row("Loudness integrado", masterBefore_.integrated, masterAfter_.integrated, "LUFS");
                row("Curto prazo máximo", masterBefore_.shortTermMax, masterAfter_.shortTermMax, "LUFS");
                row("Pico de amostra", masterBefore_.samplePeakDb, masterAfter_.samplePeakDb, "dBFS");
                row("Faixa de loudness", masterBefore_.lra, masterAfter_.lra, "LU");
                ImGui::EndTable();
            }
            const char* bn[] = {"Graves", "Médios-graves", "Médios-agudos", "Agudos"};
            for (int b = 0; b < 4; ++b) ImGui::Text("%-14s %+5.1f dB → %+5.1f dB", bn[b], masterBefore_.bands[b], masterAfter_.bands[b]);
            if (ui::ToggleButton("Ouvir sem a masterização (A/B)", &masterAB_, IM_COL32(236, 196, 80, 255))) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                for (auto& e : proj_->master->fx) if (e->tag == "masterassist") e->bypass = masterAB_;
            }
            ImGui::SameLine();
            if (ImGui::Button("Remover")) {
                {
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    Track& M = *proj_->master;
                    for (int i = (int)M.fx.size() - 1; i >= 0; --i)
                        if (M.fx[i]->tag == "masterassist") { M.fx.erase(M.fx.begin() + i); fxSlotRemoved(M, i); }
                }
                masterDone_ = false;
                commit("remover masterização");
            }
        }
    }
    ImGui::End();
}

// ===========================================================================
void App::drawLoudnessWindow() {
    engine_.masterTap = showLoudness_;
    if (!showLoudness_) return;
    tapBuf_.clear();
    engine_.drainMasterTap(tapBuf_);
    if (!tapBuf_.empty()) lmeter_.push(tapBuf_.data(), tapBuf_.size() / 2);
    double now = ImGui::GetTime();
    if (now - lastLufsSample_ > 0.1) {
        lastLufsSample_ = now;
        lufsHistory_.push_back((float)lmeter_.shortTerm());
        if (lufsHistory_.size() > 300) lufsHistory_.erase(lufsHistory_.begin());
    }
    ImGui::SetNextWindowSize(ImVec2(420 * settings_.uiScale, 330 * settings_.uiScale), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Medidor de loudness", &showLoudness_)) {
        auto big = [](const char* label, double v) {
            ImGui::BeginGroup();
            ImGui::TextDisabled("%s", label);
            ImGui::SetWindowFontScale(1.6f);
            if (v <= -69.9) ImGui::Text("  —  ");
            else ImGui::Text("%.1f", v);
            ImGui::SetWindowFontScale(1.f);
            ImGui::EndGroup();
        };
        big("Momentâneo", lmeter_.momentary()); ImGui::SameLine(0, 24);
        big("Curto prazo", lmeter_.shortTerm()); ImGui::SameLine(0, 24);
        big("Integrado", lmeter_.integrated()); ImGui::SameLine(0, 24);
        big("Pico", lmeter_.peakDb());
        ImGui::TextDisabled("LUFS (EBU R128). Referência para streaming: -14 LUFS e pico abaixo de -1 dBFS.");
        if (ImGui::Button("Zerar")) { lmeter_.reset((int)engine_.sampleRate()); lufsHistory_.clear(); }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float W = ImGui::GetContentRegionAvail().x, H = std::max(60.f, ImGui::GetContentRegionAvail().y - 4);
        ImGui::Dummy(ImVec2(W, H));
        dl->AddRectFilled(p, ImVec2(p.x + W, p.y + H), IM_COL32(18, 22, 28, 255), 4);
        auto yOf = [&](float l) { return p.y + H - clampv((l + 40.f) / 40.f, 0.f, 1.f) * H; };
        for (float l : {-30.f, -23.f, -14.f, -9.f}) {
            dl->AddLine(ImVec2(p.x, yOf(l)), ImVec2(p.x + W, yOf(l)), l == -14.f ? IM_COL32(80, 200, 150, 160) : IM_COL32(50, 56, 68, 255));
            char b[16]; snprintf(b, sizeof b, "%.0f", l);
            dl->AddText(ImVec2(p.x + 3, yOf(l) - 14), IM_COL32(120, 126, 138, 255), b);
        }
        for (size_t i = 1; i < lufsHistory_.size(); ++i) {
            float x0 = p.x + W * (i - 1) / 300.f, x1 = p.x + W * i / 300.f;
            dl->AddLine(ImVec2(x0, yOf(lufsHistory_[i - 1])), ImVec2(x1, yOf(lufsHistory_[i])), IM_COL32(255, 196, 92, 255), 2);
        }
    }
    ImGui::End();
}

// ===========================================================================
// Bateria de amostras
void App::sliceToPads(Track* t, const std::string& path) {
    if (!t || !t->inst || t->inst->sampleSlots() < 2) return;
    std::string err;
    auto s = loadSample(path, &err);
    if (!s) { setStatus(err, true); return; }
    auto onsets = detectOnsets(*s, t->inst->sampleSlots(), 0.55f);
    if (onsets.empty()) { setStatus("Nenhum transiente encontrado.", true); return; }
    TempoEstimate te = detectTempo(*s);
    bool empty = proj_->endBeat() <= 0;
    double bpm = proj_->bpm;
    if (te.confidence > 0.3 && te.bpm > 0) {
        if (empty) { std::lock_guard<std::mutex> lk(engine_.mtx); proj_->bpm = te.bpm; }
        bpm = te.bpm;
    }
    std::string stem = fs::path(path).stem().string();
    for (auto& c : stem) if (c == ' ' || c == '/') c = '_';
    Region r;
    r.id = proj_->newId();
    r.name = "Fatias — " + fs::path(path).stem().string();
    r.start = snapBeat(engine_.position());
    double scaleToProject = proj_->bpm / bpm;   // posições acompanham o andamento do projeto
    for (size_t k = 0; k < onsets.size(); ++k) {
        size_t a = onsets[k], b = k + 1 < onsets.size() ? onsets[k + 1] : s->frames;
        std::vector<float> data(s->data.begin() + a * 2, s->data.begin() + b * 2);
        std::string out = proj_->audioDir() + "/" + stem + "_fatia" + std::to_string(k + 1) + ".wav";
        if (!writeWav(out, data.data(), data.size() / 2, s->sampleRate, 24, &err)) { setStatus(err, true); return; }
        auto slice = makeSample(out, std::move(data), s->sampleRate);
        {
            std::lock_guard<std::mutex> lk(engine_.mtx);
            t->inst->setSlotSample((int)k, slice);
        }
        Note n;
        n.start = (double)a / s->sampleRate * bpm / 60.0 * scaleToProject;
        n.length = std::max(0.0625, (double)(b - a) / s->sampleRate * bpm / 60.0 * scaleToProject * 0.95);
        n.pitch = 36 + (int)k;
        n.vel = 0.85f;
        r.notes.push_back(n);
    }
    double total = (double)s->frames / s->sampleRate * bpm / 60.0 * scaleToProject;
    double bpb = proj_->beatsPerBar();
    r.length = std::max(bpb, std::round(total / bpb) * bpb);
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        t->regions.push_back(r);
    }
    selRegions_ = {r.id};
    editRegionId_ = r.id;
    commit("fatiar em pads");
    char b[200];
    snprintf(b, sizeof b, "%d fatias criadas nos pads%s.", (int)onsets.size(),
             te.confidence > 0.3 ? (" (andamento detectado: " + std::to_string((int)std::lround(te.bpm)) + " BPM)").c_str() : "");
    setStatus(b);
}

void App::drawPadKit(Track& t) {
    Instrument* inst = t.inst.get();
    float sc = settings_.uiScale;
    float pad = 92 * sc;
    ImGui::TextDisabled("Clique para ouvir • arraste arquivos do navegador para um pad • pads vazios usam o Kit Sintético");
    ImGui::BeginGroup();
    for (int row = 3; row >= 0; --row) {
        for (int col = 0; col < 4; ++col) {
            int i = row * 4 + col;
            ImGui::PushID(i);
            auto s = inst->slotSample(i);
            bool sel = selPad_ == i;
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? IM_COL32(60, 120, 130, 255) : (s ? IM_COL32(56, 66, 84, 255) : IM_COL32(40, 44, 54, 255)));
            float tw = pad - ImGui::GetStyle().FramePadding.x * 2;
            std::string label = ui::Ellipsize(inst->slotName(i), tw) + "\n" + ui::Ellipsize(s ? fs::path(s->path).stem().string() : "(sintético)", tw) + "##pad";
            ImGui::Button(label.c_str(), ImVec2(pad, pad * 0.7f));
            ImGui::PopStyleColor();
            if (ImGui::IsItemActivated()) { selPad_ = i; engine_.sendLive({t.id, 1, (uint8_t)(36 + i), 110}); }
            if (ImGui::IsItemDeactivated()) engine_.sendLive({t.id, 0, (uint8_t)(36 + i), 0});
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SN_FILE")) {
                    std::string path((const char*)pl->Data);
                    if (auto smp = loadSample(path)) {
                        { std::lock_guard<std::mutex> lk(engine_.mtx); inst->setSlotSample(i, smp); }
                        commit("amostra no pad");
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (col < 3) ImGui::SameLine(0, 4);
            ImGui::PopID();
        }
    }
    ImGui::EndGroup();
    ImGui::SameLine(0, 16);
    ImGui::BeginGroup();
    ImGui::Text("Pad selecionado: %s (nota %s)", inst->slotName(selPad_).c_str(), noteName(36 + selPad_).c_str());
    int tid = t.id;
    int padIdx = selPad_;
    if (ImGui::Button("Carregar amostra…"))
        fileDlg_.open("Amostra para o pad", FileDialog::Open, {".wav", ".flac", ".mp3", ".aif", ".aiff", ".caf", ".ogg", ".opus", ".w64", ".rf64"}, settings_.lastDir, [this, tid, padIdx](const std::string& p) {
            Track* tt = proj_->findTrack(tid);
            std::string err;
            auto smp = loadSample(p, &err);
            if (!tt || !smp) { setStatus(err, true); return; }
            { std::lock_guard<std::mutex> lk(engine_.mtx); tt->inst->setSlotSample(padIdx, smp); }
            commit("amostra no pad");
        });
    ImGui::SameLine();
    if (ImGui::Button("Limpar pad")) { { std::lock_guard<std::mutex> lk(engine_.mtx); inst->setSlotSample(selPad_, nullptr); } commit("limpar pad"); }
    if (ImGui::Button("Fatiar um loop nos 16 pads…"))
        fileDlg_.open("Loop para fatiar", FileDialog::Open, {".wav", ".flac", ".mp3", ".aif", ".aiff", ".caf", ".ogg", ".opus", ".w64", ".rf64"}, settings_.lastDir, [this, tid](const std::string& p) {
            sliceToPads(proj_->findTrack(tid), p);
        });
    help("Detecta os ataques do loop, coloca cada pedaço em um pad e cria uma região MIDI que toca o loop original — depois é só reorganizar as notas.");
    std::vector<float> vals(inst->p.begin() + selPad_ * 4, inst->p.begin() + selPad_ * 4 + 4);
    std::vector<ParamInfo> ps(inst->params().begin() + selPad_ * 4, inst->params().begin() + selPad_ * 4 + 4);
    for (auto& x : ps) x.group.clear();
    std::string prefix = "inst:";
    drawParamKnobs(vals, ps, "padp", false, nullptr, &t, prefix.c_str(), selPad_ * 4);
    for (int k = 0; k < 4; ++k) inst->p[selPad_ * 4 + k] = vals[k];
    std::vector<float> mv = {inst->p[64]};
    std::vector<ParamInfo> mp = {inst->params()[64]};
    mp[0].group.clear();
    drawParamKnobs(mv, mp, "padm", false, nullptr, &t, prefix.c_str(), 64);
    inst->p[64] = mv[0];
    ImGui::EndGroup();
}

// ===========================================================================
// Boas-vindas e modelos de projeto
void App::newFromTemplate(int which) {
    if (which == 5) { loadDemo(); showWelcome_ = false; return; }
    newProject(false);
    auto add = [&](TrackType tt, const std::string& inst, const std::string& name) {
        Track* t = addTrack(tt, inst);
        t->name = name;
        return t;
    };
    Track* rev = add(TrackType::Bus, "", "Reverb");
    rev->fx.push_back(createEffect("reverb"));
    rev->fx.back()->p[4] = 1.f;
    auto fx = [&](Track* t, std::initializer_list<const char*> ids) {
        for (auto id : ids) t->fx.push_back(createEffect(id));
    };
    switch (which) {
        case 0: {
            Track* a = add(TrackType::Audio, "", "Áudio 1");
            a->sends[0] = {rev->id, 0.15f};
            Track* s = add(TrackType::Instrument, "synth", "Sintetizador");
            s->inst->loadPreset(6);
            s->sends[0] = {rev->id, 0.2f};
            break;
        }
        case 1: {   // voz e violão
            Track* v = add(TrackType::Audio, "", "Voz");
            fx(v, {"gate", "eq", "comp", "pitchcorrect"});
            v->fx[0]->p[0] = -55;
            v->fx[1]->p[0] = 90;
            v->fx[3]->bypass = true;
            v->sends[0] = {rev->id, 0.25f};
            v->arm = true;
            v->inputChannel = 0;
            Track* g = add(TrackType::Audio, "", "Violão");
            fx(g, {"eq", "comp"});
            g->fx[0]->p[0] = 70;
            g->sends[0] = {rev->id, 0.15f};
            g->inputChannel = 1;
            proj_->bpm = 90;
            break;
        }
        case 2: {   // produção de beat
            Track* d = add(TrackType::Instrument, "padkit", "Batida");
            fx(d, {"comp", "sat"});
            d->fx[1]->p[1] = 6;
            d->fx[1]->p[3] = 0.4f;
            createDrummerRegion(d, 0, 8);
            if (Region* r = editRegion()) { r->dp.genre = 3; r->dp.complexity = 0.6f; r->name = "Baterista — Hip-hop"; regenerateRegion(*r, *proj_); }
            Track* b = add(TrackType::Instrument, "synth", "Baixo");
            b->inst->loadPreset(8);
            createSessionRegion(b, 0, 8);
            if (Region* r = editRegion()) { r->sp.chords = "Am7 Fmaj7 Dm7 E7"; r->sp.style = 1; r->name = "Sessão — " + sessionStyles()[r->sp.style]; regenerateRegion(*r, *proj_); }
            Track* k = add(TrackType::Instrument, "synth", "Arpejo");
            k->inst->loadPreset(11);
            k->midifx.push_back(createMidiEffect("arp"));
            k->midifx.back()->p[1] = 2;
            k->sends[0] = {rev->id, 0.25f};
            createSessionRegion(k, 0, 8);
            if (Region* r = editRegion()) { r->sp.chords = "Am7 Fmaj7 Dm7 E7"; r->sp.style = 6; r->name = "Sessão — " + sessionStyles()[r->sp.style]; regenerateRegion(*r, *proj_); }
            proj_->bpm = 88;
            proj_->keyRoot = 9;
            proj_->keyMinor = true;
            break;
        }
        case 3: {   // banda
            Track* d = add(TrackType::Instrument, "drums", "Bateria");
            d->sends[0] = {rev->id, 0.12f};
            createDrummerRegion(d, 0, 8);
            Track* b = add(TrackType::Instrument, "synth", "Baixo");
            b->inst->loadPreset(2);
            createSessionRegion(b, 0, 8);
            if (Region* r = editRegion()) { r->sp.chords = "G D Em C"; r->sp.style = 0; r->name = "Sessão — " + sessionStyles()[r->sp.style]; regenerateRegion(*r, *proj_); }
            Track* k = add(TrackType::Instrument, "synth", "Teclado");
            k->inst->loadPreset(6);
            k->sends[0] = {rev->id, 0.2f};
            createSessionRegion(k, 0, 8);
            if (Region* r = editRegion()) { r->sp.chords = "G D Em C"; r->sp.style = 3; r->name = "Sessão — " + sessionStyles()[r->sp.style]; regenerateRegion(*r, *proj_); }
            Track* g = add(TrackType::Audio, "", "Guitarra");
            fx(g, {"sat", "eq"});
            g->sends[0] = {rev->id, 0.15f};
            Track* v = add(TrackType::Audio, "", "Voz");
            fx(v, {"eq", "comp"});
            v->sends[0] = {rev->id, 0.25f};
            proj_->keyRoot = 7;
            break;
        }
        case 4: {   // composição com teclado
            Track* p = add(TrackType::Instrument, "synth", "Piano elétrico");
            p->inst->loadPreset(6);
            p->midifx.push_back(createMidiEffect("scale"));
            p->sends[0] = {rev->id, 0.25f};
            Track* pad = add(TrackType::Instrument, "synth", "Pad");
            pad->inst->loadPreset(1);
            pad->midifx.push_back(createMidiEffect("chord"));
            pad->sends[0] = {rev->id, 0.35f};
            showKeyboard_ = true;
            selTrackId_ = p->id;
            engine_.liveTrack = p->id;
            break;
        }
    }
    proj_->master->fx.push_back(createEffect("limiter"));
    prepareProject(*proj_, engine_.sampleRate(), MAX_CHUNK);
    undoStack_.clear();
    undoIdx_ = -1;
    commit("modelo");
    dirty_ = false;
    showWelcome_ = false;
}

void App::drawWelcome() {
    if (!showWelcome_) return;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(760 * settings_.uiScale, 0), ImGuiCond_Appearing);
    if (ImGui::Begin("Bem-vindo ao Sinusoïdale", &showWelcome_, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
        ImGui::TextWrapped("Escolha um ponto de partida. Tudo pode ser mudado depois: trilhas, instrumentos, efeitos e andamento.");
        ImGui::Spacing();
        struct Card { const char* title; const char* desc; };
        static const Card cards[] = {
            {"Projeto simples", "Uma trilha de áudio e um sintetizador, com reverb pronto."},
            {"Voz e violão", "Duas trilhas de gravação com EQ, compressor, porta de ruído e correção de afinação (desligada)."},
            {"Produção de beat", "Bateria de amostras com baterista hip-hop, baixo e arpejo em Lá menor."},
            {"Banda", "Bateria, baixo e teclado gerados automaticamente, mais trilhas para guitarra e voz."},
            {"Compor no teclado", "Piano com 'Forçar escala' (nenhuma nota errada) e pad com acordes automáticos. O teclado musical já abre."},
            {"Demonstração", "Um arranjo completo de bossa nova para ouvir e explorar."}};
        float cw = (ImGui::GetContentRegionAvail().x - 16) / 3;
        for (int i = 0; i < 6; ++i) {
            ImGui::PushID(i);
            ImGui::BeginGroup();
            ImVec2 p = ImGui::GetCursorScreenPos();
            bool clicked = ImGui::InvisibleButton("##card", ImVec2(cw, 96 * settings_.uiScale));
            bool hov = ImGui::IsItemHovered();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + cw, p.y + 96 * settings_.uiScale), hov ? IM_COL32(52, 92, 104, 255) : IM_COL32(40, 46, 58, 255), 6);
            dl->AddRectFilled(p, ImVec2(p.x + 5, p.y + 96 * settings_.uiScale), trackPaletteColor(i * 2), 3);
            ImGui::SetCursorScreenPos(ImVec2(p.x + 12, p.y + 8));
            ImGui::TextUnformatted(cards[i].title);
            ImGui::SetCursorScreenPos(ImVec2(p.x + 12, p.y + 8 + ImGui::GetTextLineHeightWithSpacing()));
            ImGui::PushTextWrapPos(p.x + cw - 8);
            ImGui::TextDisabled("%s", cards[i].desc);
            ImGui::PopTextWrapPos();
            ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + 96 * settings_.uiScale));
            ImGui::Dummy(ImVec2(cw, 4));
            ImGui::EndGroup();
            if (clicked) newFromTemplate(i);
            if (i % 3 != 2) ImGui::SameLine(0, 8);
            ImGui::PopID();
        }
        if (!settings_.recent.empty()) {
            ImGui::SeparatorText("Projetos recentes");
            std::string pick;
            for (size_t i = 0; i < std::min<size_t>(5, settings_.recent.size()); ++i)
                if (ImGui::Selectable(settings_.recent[i].c_str())) pick = settings_.recent[i];
            if (!pick.empty()) { openProject(pick); showWelcome_ = false; }
        }
        ImGui::Separator();
        if (ImGui::Checkbox("Mostrar esta tela ao iniciar", &settings_.showWelcome)) settings_.save();
        ImGui::SameLine();
        ImGui::Checkbox("Ativar ajuda rápida (F1)", &quickHelp_);
        ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 120);
        if (ImGui::Button("Abrir projeto…", ImVec2(120, 0))) {
            showWelcome_ = false;
            fileDlg_.open("Abrir projeto", FileDialog::Open, {".sinus"}, settings_.lastDir.empty() ? proj_->projectDir() : settings_.lastDir,
                          [this](const std::string& p) { openProject(p); });
        }
    }
    ImGui::End();
}

// ===========================================================================
// Ajuda rápida
void App::help(const char* text) {
    if (quickHelp_ && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) helpText_ = text;
}

void App::drawQuickHelp() {
    if (!quickHelp_) return;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    float w = 340 * settings_.uiScale;
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - w - 12, vp->WorkPos.y + vp->WorkSize.y - 40), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowSize(ImVec2(w, 0));
    ImGui::SetNextWindowBgAlpha(0.94f);
    if (ImGui::Begin("Ajuda rápida", &quickHelp_, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
                                                      ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushTextWrapPos(0);
        if (helpText_.empty()) ImGui::TextDisabled("Passe o mouse sobre um controle para ver o que ele faz. F1 liga/desliga esta janela.");
        else ImGui::TextUnformatted(helpText_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

void App::selectTake(Region& r, int idx) {
    if (idx < 0 || idx >= (int)r.takes.size()) return;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        r.activeTake = idx;
        buildComp(r);   // sem comp: usa o take; com comp: o take escolhido preenche os trechos não comprados
        r.rendered.reset();
        r.renderedKey.clear();
    }
    scheduleRender(r);
    commit("escolher take");
}

}  // namespace sn
