// Sinusoïdale — integração com o pouOS: Governador (desempenho), Flacon/armazenamento e perfil da máquina
#pragma once
#include <map>
#include <string>

namespace sn {

struct PouStatus {
    bool ok = false;               // o Governador publicou um estado recente
    std::string mode, phase, focus, pressao, frequencia;
    bool audio = false;            // o Governador reconhece áudio em uso (latência baixa)
    float cpu = 0, memLivre = 0, swap = 0;
    long horodatage = 0;
};

// O prefixo SN_POU_ROOT (variável de ambiente) permite testar com arquivos falsos.
bool pouosDetected();                                   // /usr/local/etc/pou-release
std::string pouosVersion();                             // "pouOS 1.0 (amd64, FreeBSD 15.1-RELEASE)"
PouStatus pouStatus();                                  // /var/run/pou-gouverneur.json
std::map<std::string, std::string> pouProfil();         // /var/db/pou/profil (pou-detect)
// tipo do armazenamento onde fica um caminho: nvme, ssd, hdd, usb, sd, virtuel… ("" se desconhecido)
std::string pouStorageTypeFor(const std::string& path);
// pede um modo ao Governador (auto, max, eco, off) via doas, sem senha, em segundo plano
void pouRequestGovernorMode(const std::string& mode, bool wait = false);   // wait: espera terminar (ao fechar)
// sinaliza ao Governador (versões com a correção do Sinusoïdale) que há áudio profissional em uso
void pouSignalAudio(bool active);

}  // namespace sn
