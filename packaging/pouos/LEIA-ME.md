# Sinusoïdale no pouOS

O Sinusoïdale detecta o pouOS sozinho (`/usr/local/etc/pou-release`) e se integra às camadas do sistema:

| Camada | O que o Sinusoïdale faz |
|---|---|
| **Governador** | *Modo estúdio* (Preferências ▸ pouOS, ligado por padrão): ao tocar ou gravar, pede ao Governador a potência máxima (`doas -n pou-gouverneur mode max`, já permitido pelo `doas.conf` do pouOS) e volta ao modo anterior 15 s depois de parar, ou ao fechar. Sinaliza o áudio em uso em `/tmp/pou-audio-sinusoidale-<uid>`. |
| **Flacon** | Lê a pressão de memória publicada pelo Governador e avisa, durante a reprodução, quando a máquina está usando a reserva de troca. |
| **Armazenamento** (`pou-detect`/`pou-stockage`) | Ao gravar, identifica se o projeto está num pendrive ou cartão SD e recomenda o disco interno. |
| **Eau** | O laço de desenho detecta renderização por software (perfil "Software" do Eau ou llvmpipe) e reduz o ritmo de quadros. Parado, o programa praticamente não usa CPU. |
| **Painel** | Indicador "pouOS" no transporte (laranja = modo estúdio ativo) e o estado do Governador nas Preferências. |

## Correção do Governador (recomendada)
O Governador do pouOS 1.0 só reconhece áudio pelo processo `virtual_oss`. Por isso, ele não reduz a latência do kernel (`hw.snd.latency`) nem dá prioridade de áudio ao Sinusoïdale. A correção `pou-gouverneur-sinusoidale.patch` acrescenta o Sinusoïdale à lista de áudio e lê o sinal de áudio em uso. É o mesmo arquivo nas edições de 64 e de 32 bits.

```sh
doas sh aplicar-no-pouos.sh
```

O script guarda o original (`pou-gouverneur.antes-sinusoidale`), valida e reinicia o serviço.

O Canivete e o Crossfade não exigem integração: o Sinusoïdale já é um programa nativo do FreeBSD, e o `.desktop` dele registra os projetos `.sinus`.
