#!/bin/sh
# Sinusoïdale — compila, testa e empacota em Debian, Ubuntu ou FreeBSD (i386 ou x86_64).
# Uso: ./scripts/build.sh [--deps] [--no-package] [--prefix /usr/local]
set -e
cd "$(dirname "$0")/.."
DEPS=0; PACKAGE=1; PREFIX=""
while [ $# -gt 0 ]; do
  case "$1" in
    --deps) DEPS=1 ;;
    --no-package) PACKAGE=0 ;;
    --prefix) shift; PREFIX="$1" ;;
    *) echo "Opção desconhecida: $1"; exit 1 ;;
  esac
  shift
done
OS="$(uname -s)"
ARCH="$(uname -m)"
echo ">> Sistema: $OS ($ARCH)"
SUDO=""
[ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null 2>&1 && SUDO=sudo
if [ "$DEPS" = 1 ]; then
  case "$OS" in
    Linux)   $SUDO apt-get update && $SUDO apt-get install -y build-essential cmake pkg-config libsdl2-dev libgl-dev fonts-dejavu-core liblilv-dev lv2-dev libsndfile1-dev ;;
    FreeBSD) $SUDO pkg install -y cmake pkgconf sdl2 dejavu lilv lv2 libsndfile ;;
    *) echo "Sistema não suportado: $OS"; exit 1 ;;
  esac
fi
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)"
if [ -z "$PREFIX" ]; then
  if [ "$OS" = FreeBSD ]; then PREFIX=/usr/local; else PREFIX=/usr; fi
fi
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX"
cmake --build build -j "$JOBS"
echo ">> Executando o teste do motor"
./build/sinusoidale-selftest
if [ "$PACKAGE" = 1 ]; then
  case "$OS" in
    Linux)   (cd build && cpack -G DEB) && ls -1 build/*.deb ;;
    FreeBSD) sh packaging/freebsd/build-pkg.sh ;;
  esac
fi
echo ">> Pronto. Execute ./build/sinusoidale (ou instale o pacote gerado)."
