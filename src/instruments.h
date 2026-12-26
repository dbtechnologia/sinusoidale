// Sinusoïdale — instrumentos internos
#pragma once
#include <memory>
#include "audiofile.h"
#include "common.h"
#include "dsp.h"

namespace sn {

class Instrument {
public:
    virtual ~Instrument() = default;
    virtual std::string typeId() const = 0;
    virtual std::string name() const = 0;
    virtual const std::vector<ParamInfo>& params() const = 0;
    virtual void prepare(double sr) = 0;
    virtual void noteOn(int note, float vel) = 0;
    virtual void noteOff(int note) = 0;
    virtual void allNotesOff() = 0;     // libera todas as vozes (com cauda de liberação)
    virtual void sustain(bool) {}
    virtual void pitchBend(float /*semitons*/) {}
    virtual void render(float* L, float* R, int n) = 0;   // soma ao buffer
    virtual std::vector<std::string> presets() const { return {}; }
    virtual void loadPreset(int) {}
    // encaixes de amostra (Sampler: 1; Bateria de amostras: 16)
    virtual int sampleSlots() const { return 0; }
    virtual void setSlotSample(int, std::shared_ptr<Sample>) {}
    virtual std::shared_ptr<Sample> slotSample(int) const { return nullptr; }
    virtual std::string slotName(int i) const { return "Amostra " + std::to_string(i + 1); }
    // entrada lateral (vocoder): o motor entrega o áudio da trilha escolhida antes de cada bloco
    virtual bool usesSidechain() const { return false; }
    virtual void setSidechainInput(const float*, const float*, int) {}
    void initDefaults() {
        const auto& ps = params();
        p.resize(ps.size());
        for (size_t i = 0; i < ps.size(); ++i) p[i] = ps[i].def;
    }
    std::vector<float> p;
    int presetIndex = -1;
    int sidechain = -1;
};

struct InstrumentDesc {
    std::string id, name;
};
std::vector<InstrumentDesc> builtinInstruments();
std::unique_ptr<Instrument> createInstrument(const std::string& id);
// instrumentos profissionais (instruments_pro.cpp)
void appendProInstruments(std::vector<InstrumentDesc>& v);
std::unique_ptr<Instrument> createProInstrument(const std::string& id);

// Sampler precisa de acesso à amostra carregada
class SamplerInstrument;
bool samplerSetSample(Instrument* inst, std::shared_ptr<Sample> s);
std::shared_ptr<Sample> samplerGetSample(Instrument* inst);

// Mapa de bateria (notas General MIDI) usado pela bateria e pelo sequenciador de passos
struct DrumRow {
    int note;
    const char* name;
};
const std::vector<DrumRow>& drumRows();

}  // namespace sn
