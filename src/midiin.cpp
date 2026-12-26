// Sinusoïdale — leitura de dispositivos MIDI brutos via POSIX
#include "midiin.h"
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <algorithm>
#include <filesystem>

namespace sn {

MidiInput::~MidiInput() { closeAll(); }

std::vector<std::string> MidiInput::listDevices() {
    std::vector<std::string> out;
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const char* dir : {"/dev/snd", "/dev"}) {
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            std::string n = e.path().filename().string();
            bool linux_raw = std::string(dir) == "/dev/snd" && n.rfind("midiC", 0) == 0;
            bool bsd = std::string(dir) == "/dev" && (n.rfind("umidi", 0) == 0 || (n.rfind("midi", 0) == 0 && n.size() > 4));
            if (linux_raw || bsd) out.push_back(e.path().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool MidiInput::open(const std::string& device, std::string& err) {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& d : devs_) if (d.path == device) return true;
    int fd = ::open(device.c_str(), O_RDONLY | O_NONBLOCK);
    if (fd < 0) { err = "Não foi possível abrir " + device + " (verifique permissões do grupo 'audio')."; return false; }
    Dev d;
    d.path = device; d.fd = fd;
    devs_.push_back(d);
    if (!thr_.joinable()) {
        if (pipe(wakePipe_) != 0) wakePipe_[0] = wakePipe_[1] = -1;
        stop_ = false;
        thr_ = std::thread(&MidiInput::run, this);
    } else if (wakePipe_[1] >= 0) {
        char c = 1; (void)!write(wakePipe_[1], &c, 1);
    }
    return true;
}

void MidiInput::close(const std::string& device) {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto it = devs_.begin(); it != devs_.end(); ++it)
        if (it->path == device) { ::close(it->fd); devs_.erase(it); break; }
    if (wakePipe_[1] >= 0) { char c = 1; (void)!write(wakePipe_[1], &c, 1); }
}

void MidiInput::closeAll() {
    stop_ = true;
    if (wakePipe_[1] >= 0) { char c = 1; (void)!write(wakePipe_[1], &c, 1); }
    if (thr_.joinable()) thr_.join();
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& d : devs_) ::close(d.fd);
    devs_.clear();
    for (int& p : wakePipe_) if (p >= 0) { ::close(p); p = -1; }
}

std::vector<std::string> MidiInput::openDevices() {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<std::string> r;
    for (auto& d : devs_) r.push_back(d.path);
    return r;
}

void MidiInput::run() {
    while (!stop_) {
        std::vector<pollfd> fds;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& d : devs_) fds.push_back({d.fd, POLLIN, 0});
        }
        if (wakePipe_[0] >= 0) fds.push_back({wakePipe_[0], POLLIN, 0});
        int r = poll(fds.data(), fds.size(), 500);
        if (r <= 0) continue;
        if (wakePipe_[0] >= 0 && (fds.back().revents & POLLIN)) {
            char buf[16]; (void)!read(wakePipe_[0], buf, sizeof buf);
        }
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& d : devs_) {
            uint8_t buf[256];
            ssize_t n = read(d.fd, buf, sizeof buf);
            for (ssize_t i = 0; i < n; ++i) {
                uint8_t b = buf[i];
                if (b >= 0xF8) continue;               // mensagens de tempo real
                if (b & 0x80) {
                    if (b >= 0xF0) { d.running = 0; d.pending.clear(); continue; }   // sistema comum/SysEx: ignorado
                    d.running = b; d.pending.clear();
                    continue;
                }
                if (!d.running) continue;
                d.pending.push_back(b);
                int hi = d.running & 0xF0;
                size_t need = (hi == 0xC0 || hi == 0xD0) ? 1 : 2;
                if (d.pending.size() >= need) {
                    MidiMessage m{d.running, d.pending[0], need > 1 ? d.pending[1] : (uint8_t)0};
                    d.pending.clear();
                    if (onMessage) onMessage(m);
                }
            }
        }
    }
}

}  // namespace sn
