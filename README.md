# Sinusoïdale

Estação de trabalho de áudio digital (DAW) livre, escrita em C++17, para **FreeBSD, Debian e Ubuntu**, nas arquiteturas **i386 (32 bits)** e **x86_64 (Intel e AMD)**.

## Recursos

### Novidades da versão 1.4.1 (integração com o pouOS)
- No pouOS, o Sinusoïdale se integra ao **Governador**: no *modo estúdio*, pede a potência máxima enquanto toca ou grava e devolve o modo anterior depois. Também usa o **Flacon** (aviso de pressão de memória), o **armazenamento** (aviso ao gravar em pendrive ou cartão SD) e a **Eau** (ritmo de quadros econômico com renderização por software).
- Indicador "pouOS" no transporte e painel pouOS nas Preferências.
- Inclui a correção para o Governador reconhecer o Sinusoïdale como áudio: `share/sinusoidale/pouos/` (veja o LEIA-ME de lá).
- Laço de desenho econômico (correção de 16/12 do pouOS): parado, o programa não usa CPU.

### Novidades da versão 1.4
- **Formatos de canal em todo o programa.** Cada trilha, bus, pilha e a saída podem ser:
  - **Mono:** os canais são somados antes dos efeitos e o pan posiciona a fonte.
  - **Dual mono:** os canais esquerdo e direito viram duas fontes, cada uma com seu pan.
  - **Estéreo:** pan como balanço ou "panorama estéreo" (posição + largura).
  - **Binaural (3D):** a fonte fica num ponto ao redor da cabeça, com azimute, elevação, distância, abertura e sala virtual. O controle é uma vista de cima arrastável, e tudo pode ser automatizado.
- **Áudio binaural:** modelo estrutural de HRTF (sombra da cabeça, diferença de tempo entre os ouvidos, ecos do pavilhão e do ombro, sombreamento traseiro, absorção do ar). Medido no teste: 0,67 ms e 6,7 dB entre os ouvidos a 90°.
- **Modo de canais em cada efeito inserido:** estéreo, mono, dual mono (uma instância por canal, vinculadas ou independentes), meio/lado ou só um lado.
- **Lei de pan do projeto:** −3 dB compensada, −3, −4,5, −6 dB ou balanço.
- **Monitoração da saída:** mono, só L, só R, L/R invertidos, só o lado (S), crossfeed para fones ou fones binaurais. Afeta só a escuta, nunca a exportação.
- **Exportação em estéreo, mono, dual mono (_L/_R) ou binaural.**
- **Fidelidade:**
  - Sobreamostragem com filtros de fase linear na saturação (4×), no amplificador (4×), no excitador, na saturação de fita, no FM e no analógico (2×).
  - Limitador novo com antecipação, envelope sem distorção e teto true peak.
  - Suavização automática de parâmetros em todos os efeitos internos.
  - Leitura cúbica de amostras e reamostragem sinc (SNR de 110 dB).
  - Proteção contra denormais, osciladores sem aliasing e bloqueio de DC nos instrumentos.
- **Novos instrumentos:** Piano de Cauda (modelado, com cordas inarmônicas, batimento, abafadores e ressonância simpática), Sintetizador FM de 6 operadores (8 algoritmos), Analógico (filtro ladder de atraso zero, deriva, mono/legato/poli), Conjunto de Cordas, Granular (aceita a sua amostra) e Aditivo (64 parciais).
- **Novos efeitos:** Reverb de Alta Densidade (FDN de 16 linhas), Compressor Vintage (óptico, FET, VCA), Saturação de Fita, Modelador de Transientes, Deslocador de Frequência/Anel, Dobrador (ADT), Utilitário de Canais, Panorama Binaural com órbita e Crossfeed para Fones. O menu de efeitos agora tem submenus por categoria.
- **Plugins VST3:** efeitos e instrumentos, com parâmetros automatizáveis e latência compensada. No teste, os 19 plugins VST3 livres instalados carregaram e processaram.

### Novidades da versão 1.3
- **Interface responsiva:** os painéis laterais (inspetor e navegador) e o painel inferior se redimensionam com alças arrastáveis, e os tamanhos ficam salvos. Em janelas estreitas os painéis se recolhem sozinhos e as barras de ferramentas quebram linha. Textos longos são abreviados com reticências, e as seções dos editores de plugin ficam lado a lado quando cabem.
- **Zoom pelas barras de rolagem:** no arranjo e no piano roll, arrastar o meio da barra rola a vista, e arrastar as pontas estica ou encolhe a barra, aproximando ou afastando. Há também controles deslizantes ↔ e ↕, o botão "Ajustar", Ctrl+setas e a tecla Z para mostrar o projeto inteiro.
- **Formatos de arquivo:** importa e exporta WAV, AIFF, CAF, W64, RF64 e BWF; exporta FLAC e ALAC (sem perdas, 16 ou 24 bits), Ogg Vorbis, Opus e MP3, conforme o suporte da libsndfile do sistema. Exportação com dither TPDF opcional.
- **Bancos de timbres:** novo instrumento "Tocador de Bancos" para SoundFont 2 (.sf2) e SFZ, com presets, camadas de velocidade, laços e envelopes. Se o FluidR3 GM estiver instalado, ele é carregado automaticamente.
- **Plugins CLAP:** hospedagem de efeitos e instrumentos CLAP com parâmetros automatizáveis, listas de opções e compensação de latência. Exemplos: LSP, DPF, Dragonfly e Surge XT.
- **Presets do usuário:** qualquer instrumento, efeito ou efeito MIDI pode salvar e carregar presets próprios, que valem em todos os projetos. Também há copiar e colar de parâmetros entre instâncias e comparação A/B.
- **Entrada lateral (sidechain):** o compressor, a porta de ruído, o expansor e o vocoder podem ser controlados pelo som de outra trilha. Exemplo: o bumbo "abaixando" o baixo.
- **Novos instrumentos:**
  - *Órgão de Rodas Fônicas*: 91 rodas, 9 tirantes arrastáveis, percussão, clique de tecla, vibrato/chorus V1–C3 e caixa rotativa embutida.
  - *Piano Elétrico*: modelos de pinos, palhetas e cordas percutidas, com tremolo estéreo.
  - *Tabelas de Onda*: 8 tabelas limitadas em banda, posição modulável, uníssono de até 8 vozes, filtro com drive, 2 envelopes e LFO.
  - *Modelagem Física*: corda dedilhada, corda com arco, marimba, vibrafone, sino, vidro e membrana.
  - *Vocoder*: até 32 bandas, modulado pela voz de outra trilha; sem entrada lateral, funciona como sintetizador de vogais.
- **Novos efeitos:**
  - *Espaço Convolutivo*: reverb por convolução, com 7 salas sintetizadas ou uma resposta ao impulso carregada de WAV/FLAC; tem modo reverso.
  - *EQ de Canal*: 8 bandas com inclinações de 12 a 48 dB/oitava e analisador de espectro em tempo real.
  - Dinâmica: *Compressor Multibanda* de 4 bandas, *De-esser* e *Expansor*.
  - *Amplificador e Caixa*: 6 amplificadores, 6 caixas e 3 posições de microfone.
  - *Caixa Rotativa*, *Eco de Fita* (wow, flutter e saturação), *Lo-fi / Bitcrusher* e *Excitador*.

### Novidades da versão 1.2
- **Mapa de andamento e mudanças de compasso:** a faixa "Andamento" fica na régua. Duplo clique cria uma mudança, arrastar ajusta o BPM e o botão direito apaga. Para mudar a fórmula de compasso em qualquer ponto, use o botão direito na régua. O motor, o metrônomo, o áudio, a exportação e o MIDI (importação e exportação) seguem o mapa.
- **Comping de takes:** no editor de áudio, arraste sobre o trecho bom de cada take. As transições são suavizadas automaticamente, e o resultado pode ser achatado num arquivo.
- **Flex pitch:** detecta as notas de vozes e instrumentos solo. Cada nota pode ser arrastada (em semitons, ou em cents com Alt), e há botões para corrigir tudo para a escala do projeto (100% ou 50%). A curva de vibrato original é preservada.
- **Pilhas de trilhas:** para agrupar, selecione as trilhas com Ctrl+clique e crie uma pilha de somatória. A pilha soma o som das filhas num canal com volume, efeitos, envios e solo próprios, e pode ser recolhida.
- **Grade ao vivo:** cada trilha tem células em laço e há várias cenas. O lançamento é quantizado (imediato, 1 tempo ou 1 compasso) e as células podem vir do baterista, do músico de sessão, de arquivos arrastados ou de regiões do arranjo. Uma cena inteira pode ser copiada para o arranjo.
- **Partitura:** visualização em pauta dupla com armadura, fórmula de compasso, hastes, colchetes, pontos e acidentes. Permite selecionar, ouvir, apagar e transpor notas.
- **Plugins LV2:** hospedagem via lilv, com controles automáticos (incluindo listas de opções e escala logarítmica), latência informada pelo plugin e busca por nome. Exemplos: x42, LSP, Calf, SWH.
- **Compensação de latência:** automática para efeitos com antecipação, como limitadores e plugins LV2, alinhando trilhas, buses e pilhas. A latência de gravação é compensada automaticamente ou ajustada à mão.

### Novidades da versão 1.1
- **Flex de áudio:** time-stretch (WSOLA) e transposição de regiões sem alterar a outra grandeza. Para esticar, use Ctrl+arrastar a borda da região. O processamento roda em segundo plano.
- **Andamento inteligente:** o primeiro áudio importado define o andamento do projeto, e loops curtos passam a seguir o andamento automaticamente. Também há detecção de andamento manual.
- **Efeitos MIDI:** arpejador (6 modos, swing, acentos, latch), gerador de acordes (diatônico na tonalidade do projeto), forçar escala (12 escalas) e velocidade/humanização.
- **Automação de qualquer parâmetro:** volume, pan, envios, botões de efeitos e de instrumentos, com os modos Ler e Toque (grava enquanto você mexe). Botão direito num controle abre a automação dele.
- **Gravação em ciclo:** no áudio, cada volta vira um take numa pasta de takes, com escolha e audição de cada um; no MIDI, as voltas são mescladas.
- **Assistente de masterização:** analisa loudness, picos e equilíbrio tonal e monta EQ, compressor e limitador para o destino escolhido (streaming -14, alto -9, podcast -16 ou dinâmico -18 LUFS). Tem comparação A/B.
- **Medidor de loudness EBU R128:** momentâneo, curto prazo, integrado e pico, com gráfico.
- **Correção de afinação** em tempo real (tonalidade do projeto ou escala escolhida) e **Pitch Shifter**.
- **Bateria de Amostras:** 16 pads com volume, pan, afinação e decaimento. Pads vazios usam o kit sintético. Aceita arrastar arquivos e **fatiar loops automaticamente** nos pads.
- **Para iniciantes:** tela de boas-vindas com 6 modelos (voz e violão, beat, banda, compor no teclado…), **ajuda rápida (F1)** que explica cada controle e quantização com swing.

**Gravação e reprodução**
- Gravação multipista de áudio (entrada esquerda, direita ou estéreo por trilha), com monitoração de entrada.
- Gravação MIDI pelo teclado do computador (teclado musical) ou por controladores USB.
- Contagem de um compasso, metrônomo com acento, ciclo (loop) com faixa arrastável na régua.
- Motor em tempo real com sub-blocos de 256 amostras, mudanças de ganho suaves e eventos MIDI com precisão de amostra.

**Arranjo**
- Trilhas de áudio, de instrumento e buses auxiliares, além da saída principal.
- Regiões que podem ser movidas, copiadas (Ctrl+arrastar), redimensionadas pelas duas bordas, divididas, unidas, duplicadas, silenciadas e coloridas.
- Grade com 9 resoluções (incluindo tercinas), zoom, rolagem automática e seleção por retângulo.
- Marcadores, desfazer/refazer ilimitado (até 150 passos) e reordenação de trilhas arrastando o cabeçalho.
- Automação de volume e pan por trilha, com pontos editáveis.

**Edição**
- Piano roll: lápis, seleção por retângulo, mover/redimensionar, Ctrl+arrastar para duplicar, faixa de velocidade, destaque da escala do projeto, quantização (100% e 50%), humanização, legato e transposição.
- Sequenciador de passos para bateria.
- Editor de áudio com forma de onda, ganho, normalização e fades arrastáveis.

**Geradores musicais**
- **Baterista virtual** com 12 estilos (rock, pop, funk, hip-hop, eletrônico, bossa nova, samba, reggae, metal, balada, shuffle e baião). Tem um painel XY de complexidade e intensidade, viradas, balanço, escolha das peças do kit e variações.
- **Músico de sessão** que lê cifras (C, Am7, F#m7b5, Bb7M/D, Gsus4, …) e gera baixo, acordes, comping, arpejos, pads ou batida de violão.

**Instrumentos internos**
- **Polissinte**: sintetizador subtrativo/FM de 16 vozes com 2 osciladores com antialiasing, sub-oscilador, uníssono de até 4 vozes, filtro de variáveis de estado, 2 envelopes, LFO, glide e 12 presets.
- **Kit Sintético**: bateria sintetizada no mapa General MIDI, com 3 caracteres (acústico, analógico e lo-fi).
- **Sampler**: carrega WAV, FLAC ou MP3, com nota raiz, envelope, modo one-shot e filtro.

**Mixer e efeitos**
- Canais com inserções ilimitadas, 4 envios por trilha, pan, fader e medidores de pico.
- 14 efeitos internos: EQ paramétrico de 6 bandas com curva de resposta, compressor, limitador com antecipação, porta de ruído, saturação (4 tipos), chorus/flanger, phaser, tremolo/auto-pan, eco sincronizado ao andamento com pingue-pongue, reverb algorítmico, filtro automático, imagem estéreo, correção de afinação e pitch shifter.
- Hospedeiro de **plugins LADSPA** (por exemplo swh-plugins, tap-plugins e caps).

**Arquivos**
- Projetos `.sinus` em JSON, cada um em sua própria pasta com uma subpasta `Audio/`.
- Importação de WAV, FLAC e MP3, importação e exportação de MIDI (SMF).
- Exportação da mixagem em WAV 16, 24 ou 32 bits (ponto flutuante), com normalização opcional e exportação de cada trilha separadamente (stems).
- Conversão de trilha de instrumento em áudio (bounce) e salvamento automático.

**Sistema**
- Áudio via ALSA, PulseAudio/PipeWire e JACK no Linux, e via OSS, sndio e audio(4) no FreeBSD.
- MIDI direto dos dispositivos do sistema (`/dev/snd/midiC*` no Linux, `/dev/umidi*` no FreeBSD).
- Afinador cromático, teclado musical, interface escalável (HiDPI), tema escuro e tema claro.

## Instalação rápida

### Debian / Ubuntu (amd64 ou i386)
```sh
sudo apt install ./sinusoidale_1.4.1_amd64.deb     # ou ./sinusoidale_1.4.1_i386.deb
```
Plugins e bancos gratuitos recomendados (aparecem sozinhos nos menus "Plugins VST3/CLAP/LV2/LADSPA" e no navegador):
```sh
sudo apt install lsp-plugins-vst3 lsp-plugins-clap lsp-plugins-lv2 dpf-plugins-vst3 dpf-plugins-clap dragonfly-reverb-vst3 dragonfly-reverb-clap x42-plugins calf-plugins zam-plugins swh-plugins fluid-soundfont-gm
# FreeBSD: pkg install lsp-plugins x42-plugins calf-lv2 zam-plugins fluid-soundfont
```

### Compilar a partir do código-fonte (todas as plataformas)
```sh
./scripts/build.sh --deps      # instala dependências (apt ou pkg), compila, testa e empacota
```
Você também pode fazer cada passo manualmente.

**Debian/Ubuntu:**
```sh
sudo apt install build-essential cmake pkg-config libsdl2-dev libgl-dev fonts-dejavu-core liblilv-dev lv2-dev
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
./build/sinusoidale-selftest && sudo cmake --install build
```

**FreeBSD:**
```sh
sudo pkg install cmake pkgconf sdl2 dejavu lilv lv2
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
sudo cmake --install build      # ou: sh packaging/freebsd/build-pkg.sh  (gera um .pkg)
```
O port está em `packaging/freebsd/audio/sinusoidale`. Basta copiá-lo para `/usr/ports/audio/` e rodar `make install clean`.

### i386 (32 bits)
- **Em um sistema i386 nativo** (Debian i386, FreeBSD i386), use os comandos acima sem mudanças.
- **Compilação cruzada em um Debian/Ubuntu x86_64**: rode `./scripts/build-i386.sh`, que usa multiarch e `cmake/toolchain-i386-linux.cmake` e gera um `.deb` i386.
- Por padrão o i386 usa SSE2 (Pentium 4 ou mais recente). Para CPUs mais antigas, compile com `-DSINUSOIDALE_I386_SSE2=OFF`.

## Primeiros passos
1. Abra **Arquivo → Projeto de demonstração** e aperte **Espaço**.
2. Dê um duplo clique numa região para abrir o editor e aperte **X** para ver o mixer.
3. Em **Arquivo → Preferências**, escolha o sistema de áudio, os dispositivos, o buffer e as entradas MIDI.
4. A lista de atalhos está em **Ajuda → Atalhos de teclado**.

Para usar o MIDI no Linux, seu usuário precisa estar no grupo `audio`. No FreeBSD, carregue o módulo `snd_uaudio` ou `uaudio`.

## Estrutura do código
```
src/engine.*        motor de áudio em tempo real, gravação, renderização offline
src/project.*       modelo de dados e serialização
src/dsp.*           filtros e os 14 efeitos básicos
src/dsp_pro.cpp     efeitos profissionais (convolução, EQ de canal, multibanda, amplificador…)
src/instruments_pro.cpp  órgão, piano elétrico, tabelas de onda, modelagem física, vocoder
src/clap_host.*     hospedeiro de plugins CLAP;  src/vst3_host.*  hospedeiro VST3;  src/presets.*  presets do usuário
src/spatial.*       leis de pan, panorama binaural (HRTF estrutural), crossfeed, alto-falantes virtuais
src/dsp_pro2.cpp    reverb FDN, compressor vintage, fita, transientes, deslocador, dobrador, utilitário, 3D
src/soundbank.*     SoundFont 2 e SFZ;  src/audiofile.*  formatos e codecs (libsndfile)
src/fft.h           FFT usada em convolução, analisador e tabelas de onda
src/analysis.*      time-stretch, andamento, transientes, loudness
src/midifx.*        efeitos MIDI e escalas
src/ui_extra.cpp    masterização, medidor LUFS, pads, modelos, ajuda rápida
src/ui_live.cpp     grade ao vivo, partitura, comping e flex pitch
src/lv2_host.*      hospedeiro de plugins LV2 (lilv)
src/instruments.*   Polissinte, Kit Sintético e Sampler
src/generators.*    baterista virtual, músico de sessão, quantização
src/midifile.*      SMF;  src/midiin.*  entrada MIDI;  src/ladspa_host.*  plugins
src/app.cpp, ui_*.cpp, widgets.cpp   interface (Dear ImGui)
tests/selftest.cpp  teste automático do motor (sem interface)
```

## Limitações conhecidas e próximos passos
- Ainda não há: interfaces gráficas próprias dos plugins VST3, LV2 e CLAP (usamos controles genéricos), rampas de andamento (as mudanças são instantâneas), impressão e edição de notas diretamente na partitura, gravação direta nas células da grade ao vivo e mixagem imersiva em alto-falantes (7.1.4 e objetos com exportação ADM BWF; o binaural para fones já existe; o formato Dolby Atmos em si é proprietário).
- Os instrumentos e efeitos são criações originais, com nomes, sons e presets próprios. Não são cópias dos plugins de nenhum outro programa.
- O pacote i386 é gerado sem LV2 quando a biblioteca lilv de 32 bits não está disponível no sistema de compilação. Num Debian i386 nativo basta instalar liblilv-dev.
- Não são possíveis sem modelos de IA treinados: separação de stems e músicos de sessão com timbres gravados. Também não há a biblioteca de dezenas de GB de loops e amostras.

## Licença
Código do Sinusoïdale: MIT (veja `LICENSE`). Componentes de terceiros: veja `THIRD_PARTY_LICENSES.md`.
