// Sinusoïdale — hospedeiro LADSPA
// As estruturas abaixo seguem a interface binária pública da especificação LADSPA 1.1.
#include "ladspa_host.h"
#include <dlfcn.h>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include "dsp.h"

namespace sn {
namespace {

typedef float LData;
typedef void* LHandle;
struct LRangeHint { int hint; LData lower, upper; };
struct LDescriptor {
    unsigned long uniqueId;
    const char* label;
    int properties;
    const char* name;
    const char* maker;
    const char* copyright;
    unsigned long portCount;
    const int* portDescriptors;
    const char* const* portNames;
    const LRangeHint* portRangeHints;
    void* implementationData;
    LHandle (*instantiate)(const LDescriptor*, unsigned long);
    void (*connect_port)(LHandle, unsigned long, LData*);
    void (*activate)(LHandle);
    void (*run)(LHandle, unsigned long);
    void (*run_adding)(LHandle, unsigned long);
    void (*set_run_adding_gain)(LHandle, LData);
    void (*deactivate)(LHandle);
    void (*cleanup)(LHandle);
};
typedef const LDescriptor* (*DescFn)(unsigned long);

enum { PORT_INPUT = 1, PORT_OUTPUT = 2, PORT_CONTROL = 4, PORT_AUDIO = 8 };
enum {
    H_BELOW = 0x1, H_ABOVE = 0x2, H_TOGGLED = 0x4, H_SR = 0x8, H_LOG = 0x10, H_INT = 0x20,
    H_DEF_MASK = 0x3C0, H_DEF_MIN = 0x40, H_DEF_LOW = 0x80, H_DEF_MID = 0xC0, H_DEF_HIGH = 0x100,
    H_DEF_MAX = 0x140, H_DEF_0 = 0x200, H_DEF_1 = 0x240, H_DEF_100 = 0x280, H_DEF_440 = 0x2C0
};

std::mutex g_mtx;
std::map<std::string, void*> g_libs;

void* openLib(const std::string& file) {
    auto it = g_libs.find(file);
    if (it != g_libs.end()) return it->second;
    void* h = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    g_libs[file] = h;
    return h;
}

const LDescriptor* findDesc(const std::string& file, const std::string& label) {
    void* h = openLib(file);
    if (!h) return nullptr;
    DescFn fn = (DescFn)dlsym(h, "ladspa_descriptor");
    if (!fn) return nullptr;
    for (unsigned long i = 0;; ++i) {
        const LDescriptor* d = fn(i);
        if (!d) break;
        if (label == d->label) return d;
    }
    return nullptr;
}

std::vector<std::string> searchDirs() {
    std::vector<std::string> dirs;
    if (const char* env = std::getenv("LADSPA_PATH")) {
        std::string s = env;
        size_t a = 0;
        while (a <= s.size()) {
            size_t b = s.find(':', a);
            if (b == std::string::npos) b = s.size();
            if (b > a) dirs.push_back(s.substr(a, b - a));
            a = b + 1;
        }
    }
    for (const char* d : {"/usr/lib/ladspa", "/usr/local/lib/ladspa", "/usr/lib/x86_64-linux-gnu/ladspa",
                          "/usr/lib/i386-linux-gnu/ladspa", "/usr/lib64/ladspa"})
        dirs.push_back(d);
    if (const char* home = std::getenv("HOME")) dirs.push_back(std::string(home) + "/.ladspa");
    return dirs;
}

class LadspaEffect : public Effect {
public:
    LadspaEffect(const LDescriptor* d, const std::string& id) : d_(d), id_(id) {
        for (unsigned long i = 0; i < d->portCount; ++i) {
            int pd = d->portDescriptors[i];
            if ((pd & PORT_AUDIO) && (pd & PORT_INPUT)) ains.push_back(i);
            else if ((pd & PORT_AUDIO) && (pd & PORT_OUTPUT)) aouts.push_back(i);
            else if ((pd & PORT_CONTROL) && (pd & PORT_INPUT)) cins.push_back(i);
            else if (pd & PORT_CONTROL) couts.push_back(i);
        }
        for (unsigned long port : cins) {
            const LRangeHint& h = d->portRangeHints[port];
            ParamInfo pi;
            pi.name = d->portNames[port];
            float mul = (h.hint & H_SR) ? 48000.f : 1.f;
            pi.min = (h.hint & H_BELOW) ? h.lower * mul : 0.f;
            pi.max = (h.hint & H_ABOVE) ? h.upper * mul : std::max(pi.min + 1.f, 1.f);
            if (h.hint & H_TOGGLED) { pi.min = 0; pi.max = 1; pi.flags |= PF_TOGGLE; }
            if (h.hint & H_INT) pi.flags |= PF_INT;
            bool lg = (h.hint & H_LOG) && pi.min > 0;
            if (lg) pi.flags |= PF_LOG;
            float def = pi.min;
            auto lerp = [&](float t) {
                return lg ? std::exp(std::log(pi.min) * (1 - t) + std::log(pi.max) * t) : pi.min + (pi.max - pi.min) * t;
            };
            switch (h.hint & H_DEF_MASK) {
                case H_DEF_MIN: def = pi.min; break;
                case H_DEF_LOW: def = lerp(0.25f); break;
                case H_DEF_MID: def = lerp(0.5f); break;
                case H_DEF_HIGH: def = lerp(0.75f); break;
                case H_DEF_MAX: def = pi.max; break;
                case H_DEF_0: def = 0; break;
                case H_DEF_1: def = 1; break;
                case H_DEF_100: def = 100; break;
                case H_DEF_440: def = 440; break;
                default: def = lerp(0.5f);
            }
            pi.def = clampv(def, pi.min, pi.max);
            info.push_back(pi);
        }
        initDefaults();
        ctrl.assign(cins.size(), 0.f);
        cout.assign(couts.size() + 1, 0.f);
    }
    ~LadspaEffect() override { release(); }
    std::string typeId() const override { return id_; }
    std::string name() const override { return std::string(d_->name) + " (LADSPA)"; }
    const std::vector<ParamInfo>& params() const override { return info; }
    void release() {
        for (LHandle h : inst) {
            if (d_->deactivate) d_->deactivate(h);
            d_->cleanup(h);
        }
        inst.clear();
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        release();
        int ninst = (ains.size() == 1 && aouts.size() == 1) ? 2 : 1;
        for (int k = 0; k < ninst; ++k) {
            LHandle h = d_->instantiate(d_, (unsigned long)sr);
            if (!h) continue;
            for (size_t c = 0; c < cins.size(); ++c) d_->connect_port(h, cins[c], &ctrl[c]);
            for (size_t c = 0; c < couts.size(); ++c) d_->connect_port(h, couts[c], &cout[c]);
            if (d_->activate) d_->activate(h);
            inst.push_back(h);
        }
        outL.assign(mb, 0.f); outR.assign(mb, 0.f);
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (inst.empty() || n > (int)outL.size()) return;
        for (size_t c = 0; c < ctrl.size(); ++c) ctrl[c] = p[c];
        if (inst.size() == 2) {
            d_->connect_port(inst[0], ains[0], L); d_->connect_port(inst[0], aouts[0], outL.data());
            d_->connect_port(inst[1], ains[0], R); d_->connect_port(inst[1], aouts[0], outR.data());
            d_->run(inst[0], n); d_->run(inst[1], n);
        } else {
            LHandle h = inst[0];
            d_->connect_port(h, ains[0], L);
            d_->connect_port(h, ains.size() > 1 ? ains[1] : ains[0], R);
            d_->connect_port(h, aouts[0], outL.data());
            if (aouts.size() > 1) d_->connect_port(h, aouts[1], outR.data());
            d_->run(h, n);
            if (aouts.size() == 1) std::copy(outL.begin(), outL.begin() + n, outR.begin());
        }
        std::copy(outL.begin(), outL.begin() + n, L);
        std::copy(outR.begin(), outR.begin() + n, R);
    }

private:
    const LDescriptor* d_;
    std::string id_;
    std::vector<unsigned long> ains, aouts, cins, couts;
    std::vector<ParamInfo> info;
    std::vector<float> ctrl, cout, outL, outR;
    std::vector<LHandle> inst;
};

}  // namespace

const std::vector<LadspaPluginInfo>& ladspaPlugins(bool rescan) {
    static std::vector<LadspaPluginInfo> list;
    static bool scanned = false;
    std::lock_guard<std::mutex> lk(g_mtx);
    if (scanned && !rescan) return list;
    scanned = true;
    list.clear();
    namespace fs = std::filesystem;
    for (const auto& dir : searchDirs()) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (e.path().extension() != ".so") continue;
            std::string file = e.path().string();
            void* h = openLib(file);
            if (!h) continue;
            DescFn fn = (DescFn)dlsym(h, "ladspa_descriptor");
            if (!fn) continue;
            for (unsigned long i = 0;; ++i) {
                const LDescriptor* d = fn(i);
                if (!d) break;
                LadspaPluginInfo pi;
                for (unsigned long k = 0; k < d->portCount; ++k) {
                    int pd = d->portDescriptors[k];
                    if (pd & PORT_AUDIO) (pd & PORT_INPUT) ? ++pi.audioIn : ++pi.audioOut;
                }
                bool ok = (pi.audioIn == 1 && pi.audioOut == 1) || (pi.audioIn == 2 && pi.audioOut == 2) ||
                          (pi.audioIn == 1 && pi.audioOut == 2);
                if (!ok) continue;
                pi.name = d->name ? d->name : d->label;
                pi.maker = d->maker ? d->maker : "";
                pi.file = file;
                pi.label = d->label;
                pi.id = "ladspa:" + file + ":" + pi.label;
                list.push_back(pi);
            }
        }
    }
    std::sort(list.begin(), list.end(), [](const LadspaPluginInfo& a, const LadspaPluginInfo& b) { return a.name < b.name; });
    return list;
}

std::unique_ptr<Effect> createLadspaEffect(const std::string& id) {
    // formato: ladspa:<arquivo>:<rótulo>   (o rótulo não contém ':')
    size_t last = id.rfind(':');
    if (last == std::string::npos || last <= 7) return nullptr;
    std::string file = id.substr(7, last - 7), label = id.substr(last + 1);
    std::lock_guard<std::mutex> lk(g_mtx);
    const LDescriptor* d = findDesc(file, label);
    if (!d) return nullptr;
    return std::unique_ptr<Effect>(new LadspaEffect(d, id));
}

}  // namespace sn
