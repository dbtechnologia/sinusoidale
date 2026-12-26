// Sinusoïdale — hospedeiro VST3: fábrica, componente + controlador, conexão entre eles,
// troca de estado, parâmetros (automação amostra a amostra por bloco), notas e latência.
// Usa só a interface pública (pluginterfaces, licença MIT); nenhuma parte do SDK proprietário.
#define INIT_CLASS_IID
#include "vst3_host.h"
#include <dlfcn.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include "dsp.h"
#include "instruments.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstattributes.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

namespace sn {

namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;
namespace fs = std::filesystem;

std::string utf16to8(const TChar* s) {
    std::string o;
    for (int i = 0; s[i] && i < 128; ++i) {
        uint32_t c = (uint16_t)s[i];
        if (c >= 0xD800 && c < 0xDC00 && s[i + 1]) { c = 0x10000 + ((c - 0xD800) << 10) + ((uint16_t)s[i + 1] - 0xDC00); ++i; }
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
        else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    }
    return o;
}
std::string cidHex(const TUID cid) {
    static const char* hx = "0123456789ABCDEF";
    std::string s;
    for (int i = 0; i < 16; ++i) { s += hx[((uint8_t)cid[i]) >> 4]; s += hx[((uint8_t)cid[i]) & 15]; }
    return s;
}
bool hexCid(const std::string& h, TUID out) {
    if (h.size() != 32) return false;
    for (int i = 0; i < 16; ++i) out[i] = (char)std::stoi(h.substr(i * 2, 2), nullptr, 16);
    return true;
}
bool sameIid(const TUID a, const TUID b) { return std::memcmp(a, b, 16) == 0; }

// objeto COM simples: contagem de referências; a vida útil é controlada pelo hospedeiro
#define SN_REFCOUNT                                                        \
    uint32 PLUGIN_API addRef() override { return ++refs_; }               \
    uint32 PLUGIN_API release() override { return --refs_; }              \
    std::atomic<uint32> refs_{1};

// ---------------------------------------------------------------------------
class HostAttributes final : public IAttributeList {
public:
    virtual ~HostAttributes() = default;
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IAttributeList::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; addRef(); return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs_; }
    uint32 PLUGIN_API release() override { uint32 r = --refs_; if (!r) delete this; return r; }
    tresult PLUGIN_API setInt(AttrID id, int64 v) override { ints_[id] = v; return kResultOk; }
    tresult PLUGIN_API getInt(AttrID id, int64& v) override { auto it = ints_.find(id); if (it == ints_.end()) return kResultFalse; v = it->second; return kResultOk; }
    tresult PLUGIN_API setFloat(AttrID id, double v) override { flts_[id] = v; return kResultOk; }
    tresult PLUGIN_API getFloat(AttrID id, double& v) override { auto it = flts_.find(id); if (it == flts_.end()) return kResultFalse; v = it->second; return kResultOk; }
    tresult PLUGIN_API setString(AttrID id, const TChar* s) override {
        std::u16string v; for (int i = 0; s && s[i]; ++i) v += (char16_t)s[i];
        strs_[id] = v; return kResultOk;
    }
    tresult PLUGIN_API getString(AttrID id, TChar* s, uint32 size) override {
        auto it = strs_.find(id); if (it == strs_.end()) return kResultFalse;
        uint32 n = std::min<uint32>((uint32)it->second.size(), size / sizeof(TChar) - 1);
        for (uint32 i = 0; i < n; ++i) s[i] = (TChar)it->second[i];
        s[n] = 0; return kResultOk;
    }
    tresult PLUGIN_API setBinary(AttrID id, const void* d, uint32 size) override { bins_[id].assign((const uint8_t*)d, (const uint8_t*)d + size); return kResultOk; }
    tresult PLUGIN_API getBinary(AttrID id, const void*& d, uint32& size) override {
        auto it = bins_.find(id); if (it == bins_.end()) return kResultFalse;
        d = it->second.data(); size = (uint32)it->second.size(); return kResultOk;
    }

private:
    std::atomic<uint32> refs_{1};
    std::map<std::string, int64> ints_;
    std::map<std::string, double> flts_;
    std::map<std::string, std::u16string> strs_;
    std::map<std::string, std::vector<uint8_t>> bins_;
};

class HostMessage final : public IMessage {
public:
    virtual ~HostMessage() = default;
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IMessage::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; addRef(); return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs_; }
    uint32 PLUGIN_API release() override { uint32 r = --refs_; if (!r) { if (attr_) attr_->release(); delete this; } return r; }
    FIDString PLUGIN_API getMessageID() override { return id_.c_str(); }
    void PLUGIN_API setMessageID(FIDString id) override { id_ = id ? id : ""; }
    IAttributeList* PLUGIN_API getAttributes() override { if (!attr_) attr_ = new HostAttributes; return attr_; }

private:
    std::atomic<uint32> refs_{1};
    std::string id_;
    HostAttributes* attr_ = nullptr;
};

class HostApp : public IHostApplication {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IHostApplication::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; addRef(); return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    SN_REFCOUNT
    tresult PLUGIN_API getName(String128 name) override {
        const char* n = "Sinusoidale";
        int i = 0; for (; n[i]; ++i) name[i] = (TChar)n[i];
        name[i] = 0;
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(TUID cid, TUID iid, void** obj) override {
        if (sameIid(cid, IMessage::iid) && sameIid(iid, IMessage::iid)) { *obj = (IMessage*)new HostMessage; return kResultOk; }
        if (sameIid(cid, IAttributeList::iid) && sameIid(iid, IAttributeList::iid)) { *obj = (IAttributeList*)new HostAttributes; return kResultOk; }
        *obj = nullptr; return kResultFalse;
    }
};
HostApp& hostApp() { static HostApp h; return h; }

class MemStream : public IBStream {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IBStream::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; addRef(); return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    SN_REFCOUNT
    tresult PLUGIN_API read(void* buf, int32 n, int32* got) override {
        int32 a = (int32)std::max<int64>(0, std::min<int64>(n, (int64)data.size() - pos));
        if (a > 0) std::memcpy(buf, data.data() + pos, a);
        pos += a; if (got) *got = a; return kResultOk;
    }
    tresult PLUGIN_API write(void* buf, int32 n, int32* wr) override {
        if (pos + n > (int64)data.size()) data.resize(pos + n);
        std::memcpy(data.data() + pos, buf, n); pos += n; if (wr) *wr = n; return kResultOk;
    }
    tresult PLUGIN_API seek(int64 p, int32 mode, int64* res) override {
        int64 np = mode == kIBSeekSet ? p : (mode == kIBSeekCur ? pos + p : (int64)data.size() + p);
        if (np < 0) return kResultFalse;
        pos = np; if (res) *res = pos; return kResultOk;
    }
    tresult PLUGIN_API tell(int64* p) override { if (p) *p = pos; return kResultOk; }
    std::vector<uint8_t> data;
    int64 pos = 0;
};

class ComponentHandler : public IComponentHandler {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IComponentHandler::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; addRef(); return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    SN_REFCOUNT
    tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID, ParamValue) override { return kResultOk; }
    tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32) override { return kResultOk; }
};

// filas de parâmetros (um ponto por bloco, no início)
class ParamQueue : public IParamValueQueue {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IParamValueQueue::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    ParamID PLUGIN_API getParameterId() override { return id; }
    int32 PLUGIN_API getPointCount() override { return 1; }
    tresult PLUGIN_API getPoint(int32 idx, int32& off, ParamValue& v) override { if (idx != 0) return kResultFalse; off = 0; v = value; return kResultOk; }
    tresult PLUGIN_API addPoint(int32, ParamValue v, int32& idx) override { value = v; idx = 0; return kResultOk; }
    ParamID id = 0;
    ParamValue value = 0;
};
class ParamChanges : public IParameterChanges {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IParameterChanges::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    int32 PLUGIN_API getParameterCount() override { return count; }
    IParamValueQueue* PLUGIN_API getParameterData(int32 i) override { return i >= 0 && i < count ? &q[i] : nullptr; }
    IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id, int32& idx) override {
        for (int32 i = 0; i < count; ++i) if (q[i].id == id) { idx = i; return &q[i]; }
        if (count >= (int32)q.size()) return nullptr;
        q[count].id = id; idx = count; return &q[count++];
    }
    std::vector<ParamQueue> q;
    int32 count = 0;
};
// a saída de parâmetros do plugin é aceita e ignorada
class NullParamChanges : public ParamChanges {};

class EventList : public IEventList {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (sameIid(iid, IEventList::iid) || sameIid(iid, FUnknown::iid)) { *obj = this; return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    int32 PLUGIN_API getEventCount() override { return count; }
    tresult PLUGIN_API getEvent(int32 i, Event& e) override { if (i < 0 || i >= count) return kResultFalse; e = ev[i]; return kResultOk; }
    tresult PLUGIN_API addEvent(Event& e) override { if (count >= (int32)ev.size()) return kResultFalse; ev[count++] = e; return kResultOk; }
    std::vector<Event> ev = std::vector<Event>(512);
    int32 count = 0;
};

// ---------------------------------------------------------------------------
struct Module {
    void* handle = nullptr;
    IPluginFactory* factory = nullptr;
};
std::mutex g_mtx;
std::map<std::string, Module> g_mods;

const char* archDir() {
#if defined(__x86_64__)
    return "x86_64-linux";
#elif defined(__i386__)
    return "i386-linux";
#elif defined(__aarch64__)
    return "aarch64-linux";
#else
    return "x86_64-linux";
#endif
}

IPluginFactory* openModule(const std::string& so) {
    auto it = g_mods.find(so);
    if (it != g_mods.end()) return it->second.factory;
    Module m;
    m.handle = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (m.handle) {
        using EntryFn = bool (*)(void*);
        using FactFn = IPluginFactory* (*)();
        if (auto entry = (EntryFn)dlsym(m.handle, "ModuleEntry")) entry(m.handle);
        if (auto gf = (FactFn)dlsym(m.handle, "GetPluginFactory")) m.factory = gf();
    }
    g_mods[so] = m;
    return m.factory;
}

std::vector<std::string> searchDirs() {
    std::vector<std::string> d;
    if (const char* env = std::getenv("VST3_PATH")) {
        std::string s = env;
        size_t a = 0;
        while (a <= s.size()) {
            size_t b = s.find(':', a);
            if (b == std::string::npos) b = s.size();
            if (b > a) d.push_back(s.substr(a, b - a));
            a = b + 1;
        }
    }
    if (const char* h = std::getenv("HOME")) d.push_back(std::string(h) + "/.vst3");
    for (const char* x : {"/usr/lib/vst3", "/usr/local/lib/vst3", "/usr/lib64/vst3"}) d.push_back(x);
    return d;
}

bool parseId(const std::string& id, std::string& so, std::string& cid) {
    if (id.rfind("vst3:", 0) != 0) return false;
    size_t bar = id.rfind('|');
    if (bar == std::string::npos) return false;
    so = id.substr(5, bar - 5);
    cid = id.substr(bar + 1);
    return true;
}

// ---------------------------------------------------------------------------
class Vst3Core {
public:
    ~Vst3Core() { shutdown(); }
    bool create(const std::string& so, const std::string& cidHexStr, bool instrument) {
        std::lock_guard<std::mutex> lk(g_mtx);
        IPluginFactory* f = openModule(so);
        TUID cid;
        if (!f || !hexCid(cidHexStr, cid)) return false;
        PClassInfo ci;
        for (int32 i = 0; i < f->countClasses(); ++i)
            if (f->getClassInfo(i, &ci) == kResultOk && sameIid(ci.cid, cid)) { name_ = ci.name; break; }
        if (f->createInstance(cid, IComponent::iid, (void**)&comp_) != kResultOk || !comp_) return false;
        if (comp_->initialize(&hostApp()) != kResultOk) { comp_->release(); comp_ = nullptr; return false; }
        if (comp_->queryInterface(IAudioProcessor::iid, (void**)&proc_) != kResultOk || !proc_) return false;
        // controlador: no mesmo objeto ou separado
        if (comp_->queryInterface(IEditController::iid, (void**)&ctrl_) != kResultOk || !ctrl_) {
            ctrl_ = nullptr;
            TUID ccid;
            if (comp_->getControllerClassId(ccid) == kResultOk && f->createInstance(ccid, IEditController::iid, (void**)&ctrl_) == kResultOk && ctrl_) {
                ctrl_->initialize(&hostApp());
                separateCtrl_ = true;
            }
        }
        if (ctrl_) {
            ctrl_->setComponentHandler(&handler_);
            if (separateCtrl_) {
                IConnectionPoint *a = nullptr, *b = nullptr;
                comp_->queryInterface(IConnectionPoint::iid, (void**)&a);
                ctrl_->queryInterface(IConnectionPoint::iid, (void**)&b);
                if (a && b) { a->connect(b); b->connect(a); cpComp_ = a; cpCtrl_ = b; }
                else { if (a) a->release(); if (b) b->release(); }
                MemStream st;
                if (comp_->getState(&st) == kResultOk) { st.pos = 0; ctrl_->setComponentState(&st); }
            }
        }
        // barramentos
        int32 ain = comp_->getBusCount(kAudio, kInput), aout = comp_->getBusCount(kAudio, kOutput);
        nIn_ = ain > 0 ? 1 : 0;
        if (aout <= 0) return false;
        SpeakerArrangement inArr = SpeakerArr::kStereo, outArr = SpeakerArr::kStereo;
        if (proc_->setBusArrangements(nIn_ ? &inArr : nullptr, nIn_, &outArr, 1) != kResultOk) {
            proc_->getBusArrangement(kOutput, 0, outArr);
            if (nIn_) proc_->getBusArrangement(kInput, 0, inArr);
        }
        inCh_ = nIn_ ? std::min(2, SpeakerArr::getChannelCount(inArr)) : 0;
        outCh_ = std::max(1, std::min(2, SpeakerArr::getChannelCount(outArr)));
        for (int32 i = 0; i < ain; ++i) comp_->activateBus(kAudio, kInput, i, i == 0);
        for (int32 i = 0; i < aout; ++i) comp_->activateBus(kAudio, kOutput, i, i == 0);
        int32 evIn = comp_->getBusCount(kEvent, kInput);
        if (evIn > 0) comp_->activateBus(kEvent, kInput, 0, true);
        hasEvents_ = evIn > 0;
        if (instrument && !hasEvents_) return false;
        // parâmetros
        if (ctrl_) {
            int32 n = ctrl_->getParameterCount();
            for (int32 i = 0; i < n; ++i) {
                ParameterInfo pi;
                if (ctrl_->getParameterInfo(i, pi) != kResultOk) continue;
                if (pi.flags & (ParameterInfo::kIsReadOnly | ParameterInfo::kIsHidden)) continue;
                if (pi.flags & ParameterInfo::kIsBypass) continue;
                ParamInfo info;
                info.name = utf16to8(pi.title);
                std::string units = utf16to8(pi.units);
                info.unit = units;
                double cur = ctrl_->getParamNormalized(pi.id);
                if (pi.stepCount > 0) {
                    info.flags |= PF_INT;
                    info.min = 0; info.max = (float)pi.stepCount;
                    info.def = (float)std::round(cur * pi.stepCount);
                    if (pi.stepCount == 1) info.flags |= PF_TOGGLE;
                    else if (pi.stepCount <= 32) {
                        for (int k = 0; k <= pi.stepCount; ++k) {
                            String128 s{};
                            if (ctrl_->getParamStringByValue(pi.id, (double)k / pi.stepCount, s) == kResultOk) info.choices.push_back(utf16to8(s));
                            else { info.choices.clear(); break; }
                        }
                    }
                } else {
                    info.min = 0; info.max = 1; info.def = (float)cur;
                }
                ids_.push_back(pi.id);
                steps_.push_back(pi.stepCount);
                info_.push_back(info);
            }
        }
        return true;
    }
    void shutdown() {
        if (proc_ && processing_) proc_->setProcessing(false);
        if (comp_ && active_) comp_->setActive(false);
        processing_ = active_ = false;
        if (cpComp_ && cpCtrl_) { cpComp_->disconnect(cpCtrl_); cpCtrl_->disconnect(cpComp_); }
        if (cpComp_) cpComp_->release();
        if (cpCtrl_) cpCtrl_->release();
        cpComp_ = cpCtrl_ = nullptr;
        if (ctrl_) { if (separateCtrl_) ctrl_->terminate(); ctrl_->release(); ctrl_ = nullptr; }
        if (proc_) { proc_->release(); proc_ = nullptr; }
        if (comp_) { comp_->terminate(); comp_->release(); comp_ = nullptr; }
    }
    void activate(double sr, int maxBlock) {
        if (!proc_) return;
        if (processing_) { proc_->setProcessing(false); processing_ = false; }
        if (active_) { comp_->setActive(false); active_ = false; }
        ProcessSetup ps{kRealtime, kSample32, maxBlock, sr};
        if (proc_->setupProcessing(ps) != kResultOk) return;
        active_ = comp_->setActive(true) == kResultOk;
        sr_ = sr;
        for (int c = 0; c < 2; ++c) { in_[c].assign(maxBlock, 0.f); out_[c].assign(maxBlock, 0.f); }
        sent_.assign(info_.size(), std::nanf(""));
        changes_.q.assign(info_.size() + 8, ParamQueue{});
        outChanges_.q.assign(64, ParamQueue{});
    }
    void run(float* L, float* R, int n, const std::vector<float>& p, bool add, double bpm) {
        if (!active_ || n > (int)out_[0].size()) return;
        if (!processing_) { proc_->setProcessing(true); processing_ = true; }
        changes_.count = 0;
        for (size_t i = 0; i < ids_.size() && i < p.size(); ++i) {
            if (sent_[i] == p[i]) continue;
            sent_[i] = p[i];
            int32 idx;
            if (IParamValueQueue* q = changes_.addParameterData(ids_[i], idx)) {
                double norm = steps_[i] > 0 ? p[i] / steps_[i] : p[i];
                q->addPoint(0, clampv(norm, 0.0, 1.0), idx);
                if (ctrl_) ctrl_->setParamNormalized(ids_[i], clampv(norm, 0.0, 1.0));
            }
        }
        float* ins[2] = {in_[0].data(), in_[1].data()};
        float* outs[2] = {out_[0].data(), out_[1].data()};
        if (L && nIn_) { std::copy(L, L + n, ins[0]); std::copy(R, R + n, ins[1]); }
        else { std::fill(ins[0], ins[0] + n, 0.f); std::fill(ins[1], ins[1] + n, 0.f); }
        std::fill(outs[0], outs[0] + n, 0.f); std::fill(outs[1], outs[1] + n, 0.f);
        AudioBusBuffers ib, ob;
        ib.numChannels = inCh_; ib.channelBuffers32 = ins; ib.silenceFlags = 0;
        ob.numChannels = outCh_; ob.channelBuffers32 = outs; ob.silenceFlags = 0;
        Steinberg::Vst::ProcessContext pc{};
        pc.sampleRate = sr_;
        pc.tempo = bpm;
        pc.state = Steinberg::Vst::ProcessContext::kTempoValid;
        pc.projectTimeSamples = steady_;
        outChanges_.count = 0;
        ProcessData d;
        d.processMode = kRealtime;
        d.symbolicSampleSize = kSample32;
        d.numSamples = n;
        d.numInputs = nIn_; d.inputs = nIn_ ? &ib : nullptr;
        d.numOutputs = 1; d.outputs = &ob;
        d.inputParameterChanges = &changes_;
        d.outputParameterChanges = &outChanges_;
        d.inputEvents = hasEvents_ ? &events_ : nullptr;
        d.processContext = &pc;
        proc_->process(d);
        events_.count = 0;
        steady_ += n;
        if (outCh_ == 1) std::copy(outs[0], outs[0] + n, outs[1]);
        for (int i = 0; i < n; ++i) {
            if (add) { L[i] += outs[0][i]; R[i] += outs[1][i]; }
            else { L[i] = outs[0][i]; R[i] = outs[1][i]; }
        }
    }
    void note(int key, float vel, bool on) {
        Event e{};
        e.busIndex = 0; e.sampleOffset = 0;
        e.type = on ? Event::kNoteOnEvent : Event::kNoteOffEvent;
        if (on) { e.noteOn.channel = 0; e.noteOn.pitch = (int16)key; e.noteOn.velocity = vel; e.noteOn.noteId = -1; e.noteOn.tuning = 0; e.noteOn.length = 0; }
        else { e.noteOff.channel = 0; e.noteOff.pitch = (int16)key; e.noteOff.velocity = 0; e.noteOff.noteId = -1; e.noteOff.tuning = 0; }
        events_.addEvent(e);
    }
    int latency() const { return (proc_ && active_) ? (int)proc_->getLatencySamples() : 0; }
    std::vector<ParamInfo> info_;
    std::string name_;

private:
    IComponent* comp_ = nullptr;
    IAudioProcessor* proc_ = nullptr;
    IEditController* ctrl_ = nullptr;
    IConnectionPoint *cpComp_ = nullptr, *cpCtrl_ = nullptr;
    bool separateCtrl_ = false, active_ = false, processing_ = false, hasEvents_ = false;
    int nIn_ = 1, inCh_ = 2, outCh_ = 2;
    double sr_ = 48000;
    int64 steady_ = 0;
    std::vector<ParamID> ids_;
    std::vector<int32> steps_;
    std::vector<float> sent_, in_[2], out_[2];
    ComponentHandler handler_;
    ParamChanges changes_;
    NullParamChanges outChanges_;
    EventList events_;
};

class Vst3Effect : public Effect {
public:
    explicit Vst3Effect(const std::string& id) : id_(id) {}
    bool init(const std::string& so, const std::string& cid) {
        if (!core_.create(so, cid, false)) return false;
        initDefaults();
        return true;
    }
    std::string typeId() const override { return id_; }
    std::string name() const override { return core_.name_ + " (VST3)"; }
    const std::vector<ParamInfo>& params() const override { return core_.info_; }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); core_.activate(sr, mb); }
    void process(float* L, float* R, int n, const sn::ProcessContext& ctx) override { core_.run(L, R, n, p, false, ctx.bpm); }
    int latency() const override { return core_.latency(); }

private:
    std::string id_;
    Vst3Core core_;
};

class Vst3Instrument : public Instrument {
public:
    explicit Vst3Instrument(const std::string& id) : id_(id) {}
    bool init(const std::string& so, const std::string& cid) {
        if (!core_.create(so, cid, true)) return false;
        initDefaults();
        return true;
    }
    std::string typeId() const override { return id_; }
    std::string name() const override { return core_.name_ + " (VST3)"; }
    const std::vector<ParamInfo>& params() const override { return core_.info_; }
    void prepare(double sr) override { core_.activate(sr, MAX_CHUNK); }
    void noteOn(int n, float v) override { core_.note(n, v, true); held_[n & 127] = true; }
    void noteOff(int n) override { core_.note(n, 0, false); held_[n & 127] = false; }
    void allNotesOff() override { for (int k = 0; k < 128; ++k) if (held_[k]) { core_.note(k, 0, false); held_[k] = false; } }
    void render(float* L, float* R, int n) override { core_.run(L, R, n, p, true, 120); }

private:
    std::string id_;
    Vst3Core core_;
    bool held_[128] = {};
};
}  // namespace

using namespace Steinberg;
using namespace Steinberg::Vst;

const std::vector<Vst3PluginInfo>& vst3Plugins(bool rescan) {
    static std::vector<Vst3PluginInfo> list;
    static bool done = false;
    if (done && !rescan) return list;
    done = true;
    list.clear();
    for (auto& dir : searchDirs()) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        for (auto& e : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            if (e.path().extension() != ".vst3" || !fs::is_directory(e.path(), ec)) continue;
            fs::path so = e.path() / "Contents" / archDir() / (e.path().stem().string() + ".so");
            if (!fs::exists(so, ec)) {   // alguns pacotes usam outro nome de arquivo
                fs::path d = e.path() / "Contents" / archDir();
                so.clear();
                for (auto& f : fs::directory_iterator(d, ec)) if (f.path().extension() == ".so") { so = f.path(); break; }
                if (so.empty()) continue;
            }
            std::lock_guard<std::mutex> lk(g_mtx);
            IPluginFactory* f = openModule(so.string());
            if (!f) continue;
            PFactoryInfo fi;
            std::string vendor = f->getFactoryInfo(&fi) == kResultOk ? fi.vendor : "";
            IPluginFactory2* f2 = nullptr;
            f->queryInterface(IPluginFactory2::iid, (void**)&f2);
            for (int32 i = 0; i < f->countClasses(); ++i) {
                PClassInfo ci;
                if (f->getClassInfo(i, &ci) != kResultOk) continue;
                if (std::strcmp(ci.category, kVstAudioEffectClass) != 0) continue;
                Vst3PluginInfo info;
                info.name = ci.name;
                info.vendor = vendor;
                info.bundle = e.path().string();
                info.file = so.string();
                info.cid = cidHex(ci.cid);
                if (f2) {
                    PClassInfo2 c2;
                    if (f2->getClassInfo2(i, &c2) == kResultOk) {
                        if (c2.vendor[0]) info.vendor = c2.vendor;
                        info.instrument = std::strstr(c2.subCategories, "Instrument") != nullptr;
                    }
                }
                info.id = "vst3:" + info.file + "|" + info.cid;
                list.push_back(info);
            }
            if (f2) f2->release();
        }
    }
    std::sort(list.begin(), list.end(), [](const Vst3PluginInfo& a, const Vst3PluginInfo& b) { return a.name < b.name; });
    return list;
}

std::unique_ptr<Effect> createVst3Effect(const std::string& id) {
    std::string so, cid;
    if (!parseId(id, so, cid)) return nullptr;
    auto e = std::make_unique<Vst3Effect>(id);
    if (!e->init(so, cid)) return nullptr;
    return e;
}

std::unique_ptr<Instrument> createVst3Instrument(const std::string& id) {
    std::string so, cid;
    if (!parseId(id, so, cid)) return nullptr;
    auto e = std::make_unique<Vst3Instrument>(id);
    if (!e->init(so, cid)) return nullptr;
    return e;
}

}  // namespace sn
