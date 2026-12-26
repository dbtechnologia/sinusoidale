// Sinusoïdale — motor de áudio em tempo real
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "project.h"

namespace sn {

struct AudioSettings {
    std::string backend;        // vazio = automático
    int outputDevice = -1;      // -1 = padrão
    int inputDevice = -1;
    bool enableInput = true;
    int sampleRate = 48000;
    int bufferSize = 256;
};

struct LiveEvent {
    int track = -1;     // -1: trilha selecionada (liveTrack)
    uint8_t type = 0;   // 0 note-off, 1 note-on, 2 sustain, 3 pitch bend, 4 todas as notas desligadas
    uint8_t note = 0;
    uint8_t vel = 0;
};

struct RecEvent {
    double beat;
    int track;
    uint8_t type, note, vel;
    int pass;   // volta do ciclo (gravação em ciclo)
};

class Engine {
public:
    Engine();
    ~Engine();

    // dispositivo
    bool start(const AudioSettings& s);
    void shutdown();
    bool running() const;
    std::string lastError;
    std::vector<std::string> backends() const;
    std::vector<std::string> outputDevices(const std::string& backend);
    std::vector<std::string> inputDevices(const std::string& backend);
    std::string backendName() const;
    std::string deviceName() const;
    double sampleRate() const { return sr_; }
    int blockSize() const { return block_; }
    float cpuLoad() const { return cpu_.load(); }
    bool hasInput() const { return hasInput_; }
    int roundTripLatency() const;     // estimativa entrada+saída (quadros)
    int pdcLatency() const { return pdcTotal_.load(); }
    std::atomic<bool> pdcEnabled{true};

    // projeto (o ponteiro só é trocado sob o mutex)
    std::mutex mtx;
    Project* project = nullptr;

    // transporte
    void play();
    void stopTransport();
    bool isPlaying() const { return playing_.load(); }
    void setPosition(double beat);
    double position() const { return pos_.load(); }
    bool startRecording(bool countIn);
    bool isRecording() const { return recording_.load(); }
    double recordStart() const { return recStart_; }
    std::atomic<bool> metronome{false};
    // monitoração: 0 estéreo, 1 mono, 2 só L, 3 só R, 4 L/R invertidos, 5 só lado (S), 6 fones com crossfeed, 7 fones binaural (alto-falantes virtuais)
    std::atomic<int> monitorMode{0};
    std::atomic<float> metroVol{0.6f};

    // eventos ao vivo (teclado musical, MIDI) — seguro chamar de qualquer thread
    void sendLive(const LiveEvent& e);
    std::atomic<int> liveTrack{-1};

    // gravação
    size_t drainRecordedAudio(std::vector<float>& dst);   // estéreo intercalado
    std::vector<RecEvent> takeRecordedMidi();
    int recordedMidiCount() const { return recEvCount_.load(); }

    int recordPasses() const { return recPass_.load(); }

    // derivação da saída principal (medidor de loudness)
    std::atomic<bool> masterTap{false};
    size_t drainMasterTap(std::vector<float>& dst);

    // pré-escuta de arquivo
    void preview(std::shared_ptr<Sample> s);
    void stopPreview();

    // afinador e medidores de entrada
    void inputSnapshot(std::vector<float>& out);
    std::atomic<float> inPeak{0};

    // renderização offline (exportação). soloTrack = -1: mix completo
    bool render(double startBeat, double endBeat, double tailSec, std::vector<float>& out, int soloTrack = -1);

    void processCallback(float* out, const float* in, int frames);
    struct Impl;

private:
    void processChunk(float* out, const float* in, int n, bool offline);
    void allNotesOff();
    std::unique_ptr<Impl> d;
    double sr_ = 48000;
    int block_ = 256;
    bool hasInput_ = false;
    std::atomic<bool> playing_{false}, recording_{false};
    std::atomic<double> pos_{0};
    double recStart_ = 0;
    std::atomic<float> cpu_{0};
    std::atomic<int> recEvCount_{0};
    std::atomic<int> recPass_{0};
    std::atomic<int> pdcTotal_{0};
    bool recActive_ = false;
};

}  // namespace sn
