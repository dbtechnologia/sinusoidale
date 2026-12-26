// Sinusoïdale — hospedeiro CLAP: parâmetros automáticos, notas, latência
#include "clap_host.h"
#include <dlfcn.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include "clap/clap.h"
#include "dsp.h"
#include "instruments.h"

namespace sn {
namespace {
namespace fs = std::filesystem;

std::mutex g_mtx;
struct Lib {
    void* handle = nullptr;
    const clap_plugin_entry_t* entry = nullptr;
};
std::map<std::string, Lib> g_libs;

const clap_plugin_entry_t* openEntry(const std::string& file) {
    auto it = g_libs.find(file);
    if (it != g_libs.end()) return it->second.entry;
    Lib l;
    l.handle = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (l.handle) {
        auto* e = (const clap_plugin_entry_t*)dlsym(l.handle, "clap_entry");
        if (e && clap_version_is_compatible(e->clap_version) && e->init(file.c_str())) l.entry = e;
    }
    g_libs[file] = l;
    return l.entry;
}

std::vector<std::string> searchDirs() {
    std::vector<std::string> d;
    if (const char* env = std::getenv("CLAP_PATH")) {
        std::string s = env;
        size_t a = 0;
        while (a <= s.size()) {
            size_t b = s.find(':', a);
            if (b == std::string::npos) b = s.size();
            if (b > a) d.push_back(s.substr(a, b - a));
            a = b + 1;
        }
    }
    if (const char* h = std::getenv("HOME")) d.push_back(std::string(h) + "/.clap");
    for (const char* x : {"/usr/lib/clap", "/usr/local/lib/clap", "/usr/lib64/clap", "/usr/lib/x86_64-linux-gnu/clap", "/usr/lib/i386-linux-gnu/clap"}) d.push_back(x);
    return d;
}

// ---------------------------------------------------------------------------
// host mínimo (sem interface gráfica do plugin)
const void* hostGetExtension(const clap_host_t*, const char*) { return nullptr; }
void hostRequestRestart(const clap_host_t*) {}
void hostRequestProcess(const clap_host_t*) {}
void hostRequestCallback(const clap_host_t*) {}

clap_host_t makeHost(void* data) {
    clap_host_t h;
    h.clap_version = CLAP_VERSION;
    h.host_data = data;
    h.name = "Sinusoidale";
    h.vendor = "Sinusoidale";
    h.url = "";
    h.version = "1.3";
    h.get_extension = hostGetExtension;
    h.request_restart = hostRequestRestart;
    h.request_process = hostRequestProcess;
    h.request_callback = hostRequestCallback;
    return h;
}

// lista de eventos de entrada (parâmetros + notas), ordenada por tempo
struct EvList {
    std::vector<uint8_t> storage;
    std::vector<size_t> offs;
    void clear() { storage.clear(); offs.clear(); }
    template <class T> void push(const T& ev) {
        size_t o = storage.size();
        storage.resize(o + sizeof(T));
        memcpy(&storage[o], &ev, sizeof(T));
        offs.push_back(o);
    }
    static uint32_t size(const clap_input_events_t* l) { return (uint32_t)((EvList*)l->ctx)->offs.size(); }
    static const clap_event_header_t* get(const clap_input_events_t* l, uint32_t i) {
        auto* s = (EvList*)l->ctx;
        return (const clap_event_header_t*)&s->storage[s->offs[i]];
    }
};
bool outTryPush(const clap_output_events_t*, const clap_event_header_t*) { return true; }

class ClapCore {
public:
    bool create(const std::string& file, const std::string& pid) {
        std::lock_guard<std::mutex> lk(g_mtx);
        const clap_plugin_entry_t* e = openEntry(file);
        if (!e) return false;
        auto* f = (const clap_plugin_factory_t*)e->get_factory(CLAP_PLUGIN_FACTORY_ID);
        if (!f) return false;
        host_ = makeHost(this);
        plugin_ = f->create_plugin(f, &host_, pid.c_str());
        if (!plugin_ || !plugin_->init(plugin_)) { if (plugin_) plugin_->destroy(plugin_); plugin_ = nullptr; return false; }
        name_ = plugin_->desc && plugin_->desc->name ? plugin_->desc->name : pid;
        params_ = (const clap_plugin_params_t*)plugin_->get_extension(plugin_, CLAP_EXT_PARAMS);
        latency_ = (const clap_plugin_latency_t*)plugin_->get_extension(plugin_, CLAP_EXT_LATENCY);
        auto* ap = (const clap_plugin_audio_ports_t*)plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS);
        if (ap) {
            clap_audio_port_info_t info;
            if (ap->count(plugin_, true) > 0 && ap->get(plugin_, 0, true, &info)) inCh_ = std::min<uint32_t>(2, info.channel_count);
            else inCh_ = 0;
            if (ap->count(plugin_, false) > 0 && ap->get(plugin_, 0, false, &info)) outCh_ = std::min<uint32_t>(2, info.channel_count);
        }
        if (params_) {
            uint32_t n = params_->count(plugin_);
            for (uint32_t i = 0; i < n; ++i) {
                clap_param_info_t pi;
                if (!params_->get_info(plugin_, i, &pi)) continue;
                if (pi.flags & (CLAP_PARAM_IS_HIDDEN | CLAP_PARAM_IS_READONLY)) continue;
                ParamInfo info;
                info.name = pi.name;
                if (pi.module[0]) info.group = pi.module;
                info.min = (float)pi.min_value;
                info.max = (float)std::max(pi.max_value, pi.min_value + 1e-6);
                info.def = (float)pi.default_value;
                if (pi.flags & CLAP_PARAM_IS_STEPPED) {
                    info.flags |= PF_INT;
                    int steps = (int)std::lround(pi.max_value - pi.min_value);
                    if (steps == 1) info.flags |= PF_TOGGLE;
                    else if (steps > 1 && steps <= 24) {   // nomes dos valores (listas de opções)
                        for (int k = 0; k <= steps; ++k) {
                            char txt[128] = "";
                            if (params_->value_to_text && params_->value_to_text(plugin_, pi.id, pi.min_value + k, txt, sizeof txt) && txt[0])
                                info.choices.push_back(txt);
                            else { info.choices.clear(); break; }
                        }
                        if (!info.choices.empty()) { info.min = 0; info.max = (float)steps; info.def = (float)(pi.default_value - pi.min_value); choiceOffset_[ids_.size()] = pi.min_value; }
                    }
                }
                ids_.push_back(pi.id);
                cookies_.push_back(pi.cookie);
                info_.push_back(info);
            }
        }
        return true;
    }
    ~ClapCore() {
        if (!plugin_) return;
        if (processing_) plugin_->stop_processing(plugin_);
        if (active_) plugin_->deactivate(plugin_);
        plugin_->destroy(plugin_);
    }
    void activate(double sr, int maxBlock) {
        if (!plugin_) return;
        if (processing_) { plugin_->stop_processing(plugin_); processing_ = false; }
        if (active_) plugin_->deactivate(plugin_);
        active_ = plugin_->activate(plugin_, sr, 1, (uint32_t)maxBlock);
        bufIn_[0].assign(maxBlock, 0.f); bufIn_[1].assign(maxBlock, 0.f);
        bufOut_[0].assign(maxBlock, 0.f); bufOut_[1].assign(maxBlock, 0.f);
        sent_.assign(info_.size(), std::nanf(""));
    }
    double actual(size_t i, float v) const {
        auto it = choiceOffset_.find(i);
        return it != choiceOffset_.end() ? it->second + v : v;
    }
    // processa: L/R entram (efeitos) e saem; notas pendentes vão como eventos
    void run(float* L, float* R, int n, const std::vector<float>& p, bool add) {
        if (!active_ || n > (int)bufOut_[0].size()) return;
        if (!processing_) processing_ = plugin_->start_processing(plugin_);
        events_.clear();
        for (size_t i = 0; i < ids_.size() && i < p.size(); ++i) {
            if (sent_[i] == p[i]) continue;
            sent_[i] = p[i];
            clap_event_param_value_t ev{};
            ev.header.size = sizeof ev;
            ev.header.time = 0;
            ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            ev.header.type = CLAP_EVENT_PARAM_VALUE;
            ev.param_id = ids_[i];
            ev.cookie = cookies_[i];
            ev.note_id = -1; ev.port_index = -1; ev.channel = -1; ev.key = -1;
            ev.value = actual(i, p[i]);
            events_.push(ev);
        }
        for (auto& ne : notes_) {
            clap_event_note_t ev{};
            ev.header.size = sizeof ev;
            ev.header.time = 0;
            ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            ev.header.type = ne.on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF;
            ev.note_id = -1; ev.port_index = 0; ev.channel = 0; ev.key = (int16_t)ne.key; ev.velocity = ne.vel;
            events_.push(ev);
        }
        notes_.clear();
        float* ins[2] = {bufIn_[0].data(), bufIn_[1].data()};
        float* outs[2] = {bufOut_[0].data(), bufOut_[1].data()};
        if (L) { std::copy(L, L + n, ins[0]); std::copy(R, R + n, ins[1]); }
        else { std::fill(ins[0], ins[0] + n, 0.f); std::fill(ins[1], ins[1] + n, 0.f); }
        clap_audio_buffer_t ib{}, ob{};
        ib.data32 = ins; ib.channel_count = std::max<uint32_t>(1, inCh_);
        ob.data32 = outs; ob.channel_count = std::max<uint32_t>(1, outCh_);
        clap_input_events_t iev{&events_, EvList::size, EvList::get};
        clap_output_events_t oev{nullptr, outTryPush};
        clap_process_t pr{};
        pr.steady_time = steady_;
        pr.frames_count = (uint32_t)n;
        pr.audio_inputs = inCh_ ? &ib : nullptr;
        pr.audio_inputs_count = inCh_ ? 1 : 0;
        pr.audio_outputs = &ob;
        pr.audio_outputs_count = 1;
        pr.in_events = &iev;
        pr.out_events = &oev;
        plugin_->process(plugin_, &pr);
        steady_ += n;
        if (outCh_ == 1) std::copy(outs[0], outs[0] + n, outs[1]);
        for (int i = 0; i < n; ++i) {
            if (add) { L[i] += outs[0][i]; R[i] += outs[1][i]; }
            else { L[i] = outs[0][i]; R[i] = outs[1][i]; }
        }
    }
    void note(int key, float vel, bool on) { if (notes_.size() < 256) notes_.push_back({key, vel, on}); }
    int latency() const { return (latency_ && plugin_ && active_) ? (int)latency_->get(plugin_) : 0; }
    std::vector<ParamInfo> info_;
    std::string name_;
    clap_host_t host_{};
    const clap_plugin_t* plugin_ = nullptr;

private:
    struct NoteEv { int key; float vel; bool on; };
    const clap_plugin_params_t* params_ = nullptr;
    const clap_plugin_latency_t* latency_ = nullptr;
    std::vector<clap_id> ids_;
    std::vector<void*> cookies_;
    std::map<size_t, double> choiceOffset_;
    std::vector<float> sent_, bufIn_[2], bufOut_[2];
    std::vector<NoteEv> notes_;
    EvList events_;
    uint32_t inCh_ = 2, outCh_ = 2;
    bool active_ = false, processing_ = false;
    int64_t steady_ = 0;
};

bool parseId(const std::string& id, std::string& file, std::string& pid) {
    if (id.rfind("clap:", 0) != 0) return false;
    size_t pos = id.find(".clap:", 5);
    if (pos == std::string::npos) return false;
    file = id.substr(5, pos + 5 - 5);
    pid = id.substr(pos + 6);
    return true;
}

class ClapEffect : public Effect {
public:
    explicit ClapEffect(const std::string& id) : id_(id) {}
    bool init(const std::string& file, const std::string& pid) {
        if (!core_.create(file, pid)) return false;
        initDefaults();
        return true;
    }
    std::string typeId() const override { return id_; }
    std::string name() const override { return core_.name_ + " (CLAP)"; }
    const std::vector<ParamInfo>& params() const override { return core_.info_; }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); core_.activate(sr, mb); }
    void process(float* L, float* R, int n, const ProcessContext&) override { core_.run(L, R, n, p, false); }
    int latency() const override { return core_.latency(); }

private:
    std::string id_;
    ClapCore core_;
};

class ClapInstrument : public Instrument {
public:
    explicit ClapInstrument(const std::string& id) : id_(id) {}
    bool init(const std::string& file, const std::string& pid) {
        if (!core_.create(file, pid)) return false;
        initDefaults();
        return true;
    }
    std::string typeId() const override { return id_; }
    std::string name() const override { return core_.name_ + " (CLAP)"; }
    const std::vector<ParamInfo>& params() const override { return core_.info_; }
    void prepare(double sr) override { core_.activate(sr, MAX_CHUNK); }
    void noteOn(int n, float v) override { core_.note(n, v, true); held_[n] = true; }
    void noteOff(int n) override { core_.note(n, 0, false); held_[n] = false; }
    void allNotesOff() override { for (int k = 0; k < 128; ++k) if (held_[k]) { core_.note(k, 0, false); held_[k] = false; } }
    void render(float* L, float* R, int n) override { core_.run(L, R, n, p, true); }

private:
    std::string id_;
    ClapCore core_;
    bool held_[128] = {};
};

}  // namespace

const std::vector<ClapPluginInfo>& clapPlugins(bool rescan) {
    static std::vector<ClapPluginInfo> list;
    static bool done = false;
    if (done && !rescan) return list;
    done = true;
    list.clear();
    for (auto& dir : searchDirs()) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        for (auto& e : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            if (e.path().extension() != ".clap") continue;
            std::string file = e.path().string();
            std::lock_guard<std::mutex> lk(g_mtx);
            const clap_plugin_entry_t* en = openEntry(file);
            if (!en) continue;
            auto* f = (const clap_plugin_factory_t*)en->get_factory(CLAP_PLUGIN_FACTORY_ID);
            if (!f) continue;
            uint32_t n = f->get_plugin_count(f);
            for (uint32_t i = 0; i < n; ++i) {
                const clap_plugin_descriptor_t* d = f->get_plugin_descriptor(f, i);
                if (!d || !d->id) continue;
                ClapPluginInfo info;
                info.pluginId = d->id;
                info.name = d->name ? d->name : d->id;
                info.vendor = d->vendor ? d->vendor : "";
                info.file = file;
                info.id = "clap:" + file + ":" + info.pluginId;
                if (d->features)
                    for (const char* const* ft = d->features; *ft; ++ft)
                        if (!strcmp(*ft, CLAP_PLUGIN_FEATURE_INSTRUMENT)) info.instrument = true;
                list.push_back(info);
            }
        }
    }
    std::sort(list.begin(), list.end(), [](const ClapPluginInfo& a, const ClapPluginInfo& b) { return a.name < b.name; });
    return list;
}

std::unique_ptr<Effect> createClapEffect(const std::string& id) {
    std::string file, pid;
    if (!parseId(id, file, pid)) return nullptr;
    auto e = std::make_unique<ClapEffect>(id);
    if (!e->init(file, pid)) return nullptr;
    return e;
}

std::unique_ptr<Instrument> createClapInstrument(const std::string& id) {
    std::string file, pid;
    if (!parseId(id, file, pid)) return nullptr;
    auto e = std::make_unique<ClapInstrument>(id);
    if (!e->init(file, pid)) return nullptr;
    return e;
}

}  // namespace sn
