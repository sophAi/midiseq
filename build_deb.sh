#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Auto-parse version from CMakeLists.txt
DEFAULT_VERSION="$(sed -n 's/^[[:space:]]*project(midiseq[[:space:]][[:space:]]*VERSION[[:space:]][[:space:]]*\([0-9][^[:space:]]*\).*/\1/p' "${ROOT_DIR}/CMakeLists.txt" | head -n1)"
VERSION="${VERSION:-${DEFAULT_VERSION:-0.1.0}}"
BUILD_DIR="${ROOT_DIR}/build-deb"
OUTPUT_DIR="${ROOT_DIR}/dist"
SKIP_TESTS=0
DO_INSTALL=0

usage() {
    cat <<EOF
Usage: $(basename "$0") [OPTIONS]

Build a Debian (.deb) package for midiseq targeting
Linux Mint MATE 22.3 (Zena / Ubuntu 24.04 Noble).

Options:
  --version <ver>       Package version (default: ${VERSION})
  --build-dir <dir>     CMake build directory (default: ${BUILD_DIR})
  --output-dir <dir>    Output directory for .deb (default: ${OUTPUT_DIR})
  --skip-tests          Skip running ctest before packaging
  --install             Install the built .deb via 'sudo apt install'
  -h, --help            Show this help message

Examples:
  ./build_deb.sh
  ./build_deb.sh --version 0.1.1
  ./build_deb.sh --skip-tests --install
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --version)
            VERSION="$2"; shift 2 ;;
        --build-dir)
            BUILD_DIR="$2"; shift 2 ;;
        --output-dir)
            OUTPUT_DIR="$2"; shift 2 ;;
        --skip-tests)
            SKIP_TESTS=1; shift ;;
        --install)
            DO_INSTALL=1; shift ;;
        -h|--help)
            usage; exit 0 ;;
        *)
            echo "ERROR: Unknown option: $1" >&2
            usage >&2
            exit 1 ;;
    esac
done

# Preflight tool check
MISSING=()
for cmd in cmake g++ dpkg dpkg-deb dpkg-shlibdeps strip ldd; do
    command -v "$cmd" >/dev/null 2>&1 || MISSING+=("$cmd")
done
if [[ ${#MISSING[@]} -gt 0 ]]; then
    echo "ERROR: Missing required build tools: ${MISSING[*]}" >&2
    echo "Install them on Linux Mint 22.3 / Ubuntu 24.04 with:" >&2
    echo "  sudo apt update && sudo apt install -y build-essential cmake libasound2-dev qt6-base-dev dpkg-dev binutils" >&2
    exit 1
fi

ARCH="$(dpkg --print-architecture)"
OUT_DEB="${OUTPUT_DIR}/midiseq_${VERSION}_${ARCH}.deb"

# Prefer system toolchain & ignore Conda prefixes so only Noble system libs are linked.
SYS_CXX="$(command -v /usr/bin/g++ || command -v g++)"
CMAKE_ARGS=(
    -S "${ROOT_DIR}"
    -B "${BUILD_DIR}"
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_CXX_COMPILER="${SYS_CXX}"
    -DCMAKE_INSTALL_PREFIX=/usr
    -DMIDISEQ_BUILD_GUI=ON
)
if [[ -d /opt/anaconda3 ]]; then
    CMAKE_ARGS+=(-DCMAKE_IGNORE_PREFIX_PATH=/opt/anaconda3)
fi

echo "=== Configuring midiseq ${VERSION} (${ARCH}) ==="
env -u CONDA_PREFIX -u CONDA_DEFAULT_ENV -u LD_LIBRARY_PATH \
    PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin" \
    cmake "${CMAKE_ARGS[@]}"

echo "=== Building (Release) ==="
env -u CONDA_PREFIX -u CONDA_DEFAULT_ENV -u LD_LIBRARY_PATH \
    PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin" \
    cmake --build "${BUILD_DIR}" -j"$(nproc)"

# Ensure both GUI and CLI binaries exist
for bin in midiseq_gui midiseq_cli; do
    if [[ ! -x "${BUILD_DIR}/${bin}" ]]; then
        echo "ERROR: Expected binary not found: ${BUILD_DIR}/${bin}" >&2
        if [[ "${bin}" == "midiseq_gui" ]]; then
            echo "Hint: install Qt6 dev headers with: sudo apt install -y qt6-base-dev" >&2
        fi
        exit 1
    fi
done

# Sanity check: binaries must not link against Anaconda libraries
for bin in midiseq_gui midiseq_cli; do
    if ldd "${BUILD_DIR}/${bin}" | grep -q '/opt/anaconda'; then
        echo "ERROR: ${bin} unexpectedly links against /opt/anaconda libraries!" >&2
        ldd "${BUILD_DIR}/${bin}" | grep '/opt/anaconda' >&2
        exit 1
    fi
done

if [[ "${SKIP_TESTS}" -eq 0 ]]; then
    echo "=== Running CTest ==="
    env -u CONDA_PREFIX -u CONDA_DEFAULT_ENV -u LD_LIBRARY_PATH \
        PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin" \
        ctest --test-dir "${BUILD_DIR}" --output-on-failure
fi

WORK_DIR="$(mktemp -d)"
cleanup() {
    rm -rf "${WORK_DIR}"
}
trap cleanup EXIT

STAGE_DIR="${WORK_DIR}/pkg"
mkdir -p "${STAGE_DIR}/DEBIAN" "${STAGE_DIR}/usr/share/doc/midiseq" "${OUTPUT_DIR}"

echo "=== Staging package files ==="
DESTDIR="${STAGE_DIR}" cmake --install "${BUILD_DIR}" --prefix /usr

strip --strip-unneeded "${STAGE_DIR}/usr/bin/midiseq_gui" "${STAGE_DIR}/usr/bin/midiseq_cli"
ln -sf midiseq_gui "${STAGE_DIR}/usr/bin/midiseq"

cat > "${STAGE_DIR}/usr/share/doc/midiseq/copyright" <<EOF
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: midiseq
Source: https://github.com/sophAi/midiseq

Files: *
Copyright: 2026 sophAi
License: All-Rights-Reserved-or-Upstream
 See https://github.com/sophAi/midiseq for upstream licensing details.
EOF

# Resolve exact runtime dependencies via dpkg-shlibdeps in a minimal dummy source tree
echo "=== Resolving runtime shared library dependencies ==="
SHLIB_DIR="${WORK_DIR}/shlib"
mkdir -p "${SHLIB_DIR}/debian"
cat > "${SHLIB_DIR}/debian/control" <<EOF
Source: midiseq
Section: sound
Priority: optional
Maintainer: sophAi <noreply@github.com>

Package: midiseq
Architecture: ${ARCH}
EOF

SHLIBS_LINE="$(cd "${SHLIB_DIR}" && dpkg-shlibdeps -O "${STAGE_DIR}/usr/bin/midiseq_gui" "${STAGE_DIR}/usr/bin/midiseq_cli")"
DEPENDS="${SHLIBS_LINE#shlibs:Depends=}"
if [[ -z "${DEPENDS}" ]]; then
    echo "ERROR: dpkg-shlibdeps returned empty Depends!" >&2
    exit 1
fi
echo "Resolved Depends: ${DEPENDS}"

INSTALLED_SIZE="$(du -sk "${STAGE_DIR}/usr" | awk '{print $1}')"

cat > "${STAGE_DIR}/DEBIAN/control" <<EOF
Package: midiseq
Version: ${VERSION}
Section: sound
Priority: optional
Architecture: ${ARCH}
Maintainer: sophAi <noreply@github.com>
Homepage: https://github.com/sophAi/midiseq
Depends: ${DEPENDS}
Suggests: alsa-utils, fluidsynth
Installed-Size: ${INSTALLED_SIZE}
Description: Pure 16-channel ALSA MIDI sequencer (Cakewalk PA9 x Tracker)
 midiseq is a pure 16-channel Linux ALSA sequencer MIDI workstation with no
 audio processing or built-in tone definitions. It combines a Cakewalk Pro
 Audio 9 inspired MDI layout, an enhanced Piano Roll with switchable
 Velocity/Pitch Bend/CC controller lanes, a keyboard-driven Tracker editor,
 non-destructive chord/arpeggiator/scale processors, SMF Type 1 I/O, and
 paced SYXG100 .syx project embedding.
EOF

cat > "${STAGE_DIR}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
    if command -v update-mime-database >/dev/null 2>&1; then
        update-mime-database /usr/share/mime || true
    fi
fi
exit 0
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postinst"

cat > "${STAGE_DIR}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
    if command -v update-mime-database >/dev/null 2>&1; then
        update-mime-database /usr/share/mime || true
    fi
fi
exit 0
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postrm"

echo "=== Building ${OUT_DEB} ==="
dpkg-deb --root-owner-group --build "${STAGE_DIR}" "${OUT_DEB}"

echo ""
echo "Successfully built: ${OUT_DEB}"
ls -lh "${OUT_DEB}"

if [[ "${DO_INSTALL}" -eq 1 ]]; then
    echo "=== Installing ${OUT_DEB} ==="
    sudo apt install -y "${OUT_DEB}"
else
    echo ""
    echo "To install on Linux Mint MATE 22.3:"
    echo "  sudo apt install ${OUT_DEB}"
fi
