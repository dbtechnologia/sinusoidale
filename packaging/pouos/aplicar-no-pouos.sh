#!/bin/sh
# Sinusoïdale ↔ pouOS: faz o Governador reconhecer o Sinusoïdale como áudio em uso
# (latência baixa no kernel, prioridade de áudio, frequência nunca no mínimo).
# Uso (como root, no pouOS 64 ou 32 bits):  sh aplicar-no-pouos.sh
set -e
ALVO=/usr/local/sbin/pou-gouverneur
AQUI="$(cd "$(dirname "$0")" && pwd)"
[ -f /usr/local/etc/pou-release ] || { echo "Este computador não é um pouOS."; exit 1; }
[ -f "$ALVO" ] || { echo "Governador não encontrado em $ALVO."; exit 1; }
if grep -q "sinusoidale_actif" "$ALVO"; then echo "O Governador já reconhece o Sinusoïdale."; exit 0; fi
cp -p "$ALVO" "$ALVO.antes-sinusoidale"
if ! patch -s -d / -p1 < "$AQUI/pou-gouverneur-sinusoidale.patch"; then
    cp -p "$ALVO.antes-sinusoidale" "$ALVO"
    echo "A correção não se aplica a esta versão do Governador; nada foi alterado."; exit 1
fi
/usr/local/bin/python3.12 -m py_compile "$ALVO" 2>/dev/null || { cp -p "$ALVO.antes-sinusoidale" "$ALVO"; echo "Erro ao validar; original restaurado."; exit 1; }
service pou_gouverneur restart >/dev/null 2>&1 || true
# persistência do Live: a cópia em /conf/base também recebe a correção, quando existir
[ -f /conf/base/usr/local/sbin/pou-gouverneur ] && cp -p "$ALVO" /conf/base/usr/local/sbin/pou-gouverneur 2>/dev/null || true
echo "Pronto: o Governador agora reconhece o Sinusoïdale. Cópia do original: $ALVO.antes-sinusoidale"
