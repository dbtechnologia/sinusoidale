#!/bin/sh
# Compila o Sinusoïdale para i386 em um Debian/Ubuntu x86_64 (multiarch) e gera um .deb i386.
# Em um sistema i386 nativo, use simplesmente ./scripts/build.sh
set -e
cd "$(dirname "$0")/.."
SUDO=""; [ "$(id -u)" -ne 0 ] && SUDO=sudo
$SUDO dpkg --add-architecture i386
$SUDO apt-get update
$SUDO apt-get install -y g++-multilib cmake pkg-config libsdl2-2.0-0:i386 libgl1:i386 libgl-dev:i386 libsndfile1:i386
ROOT=""
if ! $SUDO apt-get install -y libsdl2-dev:i386; then
  # Algumas versões do Ubuntu não deixam instalar o -dev:i386 junto do amd64:
  # nesse caso os cabeçalhos são extraídos para uma raiz separada.
  ROOT="$(pwd)/build-i386-root"
  mkdir -p "$ROOT" /tmp/sn-i386-debs
  (cd /tmp/sn-i386-debs && apt-get download libsdl2-dev:i386 libsndfile1:i386 libsndfile1-dev:i386 \
     libflac12t64:i386 libvorbis0a:i386 libvorbisenc2:i386 libogg0:i386 libopus0:i386 libmpg123-0t64:i386 libmp3lame0:i386 || \
   cd /tmp/sn-i386-debs && apt-get download libsdl2-dev:i386)
  for f in /tmp/sn-i386-debs/*.deb; do dpkg -x "$f" "$ROOT"; done
  ln -sf /usr/lib/i386-linux-gnu/libSDL2-2.0.so.0 "$ROOT/usr/lib/i386-linux-gnu/libSDL2.so"
  # o sndfile.pc exige os .pc das dependências privadas; arquivos mínimos bastam para ligar dinamicamente
  for m in flac ogg vorbis vorbisenc opus libmpg123; do
    pc="$ROOT/usr/lib/i386-linux-gnu/pkgconfig/$m.pc"
    [ -f "$pc" ] || printf "Name: %s\nDescription: i386\nVersion: 1.0\nLibs:\nCflags:\n" "$m" > "$pc"
  done
fi
SN_I386_ROOT="$ROOT" cmake -B build-i386 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-i386-linux.cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build-i386 -j "$(nproc)"
./build-i386/sinusoidale-selftest
(cd build-i386 && cpack -G DEB)
ls -1 build-i386/*.deb
