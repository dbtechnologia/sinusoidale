// Sinusoïdale — efeitos MIDI (antes do instrumento)
#pragma once
#include <memory>
#include "common.h"

namespace sn {

struct MidiEv {
    int off;          // quadro dentro do bloco
    uint8_t type;     // 0 note-off, 1 note-on, 2 sustain, 3 pitch bend, 4 todas desligadas
    int note;
    float vel;        // velocidade 0..1 (sustain: >=0.5 liga; bend: semitons)
};

class MidiEffect {
public:
    virtual ~MidiEffect() = default;
    virtual std::string typeId() const = 0;
    virtual std::string name() const = 0;
    virtual const std::vector<ParamInfo>& params() const = 0;
    // transforma os eventos do bloco (n quadros); a lista volta ordenada por 'off'
    virtual void process(std::vector<MidiEv>& evs, int n, const ProcessContext& ctx) = 0;
    virtual void reset() {}
    void initDefaults() {
        const auto& ps = params();
        p.resize(ps.size());
        for (size_t i = 0; i < ps.size(); ++i) p[i] = ps[i].def;
    }
    std::vector<float> p;
    bool bypass = false;
};

struct MidiFxDesc {
    std::string id, name;
};
std::vector<MidiFxDesc> builtinMidiEffects();
std::unique_ptr<MidiEffect> createMidiEffect(const std::string& id);

// escalas compartilhadas com o editor e a correção de afinação
const std::vector<std::string>& scaleNames();
const std::vector<int>& scaleIntervals(int scale);
int snapToScale(int note, int root, int scale, int mode /*0 mais próxima, 1 acima, 2 abaixo*/);

}  // namespace sn
