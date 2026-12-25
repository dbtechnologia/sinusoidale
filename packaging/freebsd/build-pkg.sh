#!/bin/sh
# Gera um pacote binário do FreeBSD (.pkg) sem precisar da árvore de ports.
# Uso (na raiz do código): sh packaging/freebsd/build-pkg.sh
set -e
cd "$(dirname "$0")/../.."
VERSION=1.2.0
ARCH="$(uname -p)"   # amd64 ou i386
ABI="$(pkg config abi)"
STAGE="$(pwd)/build-freebsd-stage"
rm -rf "$STAGE"
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build build -j "$(sysctl -n hw.ncpu)"
DESTDIR="$STAGE" cmake --install build
strip "$STAGE/usr/local/bin/sinusoidale" || true
META="$(pwd)/build-freebsd-meta"
rm -rf "$META"; mkdir -p "$META"
cat > "$META/+MANIFEST" <<MANIFEST
name: sinusoidale
version: "$VERSION"
origin: audio/sinusoidale
comment: "Digital audio workstation (DAW)"
www: "https://example.org/sinusoidale"
maintainer: "sinusoidale@localhost"
prefix: /usr/local
abi: "$ABI"
arch: "$ABI"
licenselogic: single
licenses: [MIT]
desc: "Sinusoidale: estacao de trabalho de audio digital livre (gravacao, MIDI, mixer, efeitos)."
categories: [audio]
deps: {
  sdl2: { origin: devel/sdl20, version: "2.0" },
  dejavu: { origin: x11-fonts/dejavu, version: "2.37" },
  lilv: { origin: audio/lilv, version: "0.24" }
}
MANIFEST
(cd "$STAGE" && find usr/local -type f -o -type l | sed 's|^usr/local/|/usr/local/|') > "$META/plist"
pkg create -M "$META/+MANIFEST" -r "$STAGE" -p "$META/plist" -o .
echo "Pacote gerado: $(ls -1 sinusoidale-$VERSION*.pkg)"
echo "Instale com: sudo pkg add ./sinusoidale-$VERSION.pkg"
