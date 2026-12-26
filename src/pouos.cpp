// Sinusoïdale — integração com o pouOS
#include "pouos.h"
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <regex>
#include <sstream>
#include <thread>
#include "nlohmann/json.hpp"

namespace sn {

static std::string root() {
    const char* r = std::getenv("SN_POU_ROOT");
    return r ? r : "";
}

static std::map<std::string, std::string> readKv(const std::string& path) {
    std::map<std::string, std::string> kv;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        kv[k] = v;
    }
    return kv;
}

bool pouosDetected() {
    struct stat st;
    return stat((root() + "/usr/local/etc/pou-release").c_str(), &st) == 0;
}

std::string pouosVersion() {
    auto kv = readKv(root() + "/usr/local/etc/pou-release");
    if (kv.empty()) return "";
    std::string s = kv["NAME"] + " " + kv["VERSION"];
    if (!kv["ARCH"].empty()) s += " (" + kv["ARCH"] + (kv["FREEBSD"].empty() ? "" : ", FreeBSD " + kv["FREEBSD"]) + ")";
    return s;
}

PouStatus pouStatus() {
    PouStatus st;
    std::ifstream f(root() + "/var/run/pou-gouverneur.json");
    if (!f) return st;
    try {
        auto j = nlohmann::json::parse(f);
        st.horodatage = j.value("horodatage", 0L);
        st.mode = j.value("mode", std::string());
        st.phase = j.value("phase", std::string());
        st.focus = j.value("focus", std::string());
        st.pressao = j.value("pression", std::string());
        st.frequencia = j.value("frequence", std::string());
        st.audio = j.value("audio", false);
        st.cpu = j.value("cpu", 0.f);
        st.memLivre = j.value("memoire_libre", 0.f);
        st.swap = j.value("swap", 0.f);
        // estado antigo (Governador parado) não conta
        st.ok = st.horodatage > 0 && (std::getenv("SN_POU_ROOT") || std::labs((long)std::time(nullptr) - st.horodatage) < 30);
    } catch (...) {
        st.ok = false;
    }
    return st;
}

std::map<std::string, std::string> pouProfil() { return readKv(root() + "/var/db/pou/profil"); }

std::string pouStorageTypeFor(const std::string& path) {
    auto prof = pouProfil();
    if (prof.empty()) return "";
    std::string dev;
    std::string cmd = "df -P '" + path + "' 2>/dev/null";
    if (const char* fake = std::getenv("SN_POU_DF")) dev = fake;   // testes
    else if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[512];
        int ln = 0;
        while (fgets(buf, sizeof buf, p)) if (++ln == 2) { std::istringstream is(buf); is >> dev; }
        pclose(p);
    }
    if (dev.empty()) return "";
    // ZFS: conjunto de dados do sistema (zroot/…, pouOS/…) mora no disco raiz
    if (dev.rfind("/dev/", 0) != 0) return prof["RACINE_TYPE"];
    std::smatch m;
    std::string name = dev.substr(5);
    static const std::regex base(R"(^([a-z]+[0-9]+)(p[0-9]+|s[0-9]+[a-h]?)?(\.eli)?$)");
    if (std::regex_match(name, m, base)) name = m[1];
    std::istringstream ds(prof["DISQUES"]);
    std::string e;
    while (ds >> e) {
        size_t a = e.find(':');
        if (a == std::string::npos) continue;
        if (e.substr(0, a) == name) {
            size_t b = e.find(':', a + 1);
            return e.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
        }
    }
    return name == prof["RACINE_DISQUE"] ? prof["RACINE_TYPE"] : "";
}

void pouRequestGovernorMode(const std::string& mode) {
    if (mode != "auto" && mode != "max" && mode != "eco" && mode != "off") return;
    if (std::getenv("SN_POU_ROOT")) return;   // testes: nunca muda o sistema
    std::thread([mode] {
        std::string cmd = "doas -n /usr/local/sbin/pou-gouverneur mode " + mode + " >/dev/null 2>&1";
        int r = std::system(cmd.c_str());
        (void)r;
    }).detach();
}

void pouSignalAudio(bool active) {
    // arquivo por usuário em /tmp; o Governador corrigido (packaging/pouos) o lê como "áudio em uso"
    std::string f = root() + "/tmp/pou-audio-sinusoidale-" + std::to_string(getuid());
    if (active) { std::ofstream(f) << getpid() << "\n"; }
    else std::remove(f.c_str());
}

}  // namespace sn
