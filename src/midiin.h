// Sinusoïdale — entrada MIDI por dispositivos brutos (ALSA rawmidi no Linux, umidi no FreeBSD)
#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sn {

struct MidiMessage {
    uint8_t status, d1, d2;
};

class MidiInput {
public:
    ~MidiInput();
    static std::vector<std::string> listDevices();
    bool open(const std::string& device, std::string& err);
    void close(const std::string& device);
    void closeAll();
    std::vector<std::string> openDevices();
    std::function<void(const MidiMessage&)> onMessage;   // chamado na thread de leitura

private:
    struct Dev {
        std::string path;
        int fd = -1;
        uint8_t running = 0;
        std::vector<uint8_t> pending;
    };
    void run();
    std::mutex mtx_;
    std::vector<Dev> devs_;
    std::thread thr_;
    std::atomic<bool> stop_{false};
    int wakePipe_[2] = {-1, -1};
};

}  // namespace sn
