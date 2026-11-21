#!/usr/bin/env bash
# Build dist/libkeeper-<version>-macos-<arch>.dmg (see docs/packaging.md). Run on macOS.
#
# Environment:
#   QT_PREFIX                Qt kit, e.g. ~/Qt/6.8.3/macos (default: $QT_ROOT_DIR from
#                            install-qt-action, else `brew --prefix qt`). Needs the Qt PDF module
#                            for PDF covers.
#   CMAKE_OSX_ARCHITECTURES  arm64 | x86_64 | "arm64;x86_64" (universal; needs a universal Qt,
#                            which the online-installer kit is). Default: the host arch.
#   CMAKE_OSX_DEPLOYMENT_TARGET  default 12.0 (Qt 6.8 minimum is macOS 12).
#   CODESIGN_IDENTITY        "Developer ID Application: ..." to sign (hardened runtime);
#                            unset → ad-hoc signature (required on Apple Silicon after
#                            macdeployqt rewrote the binaries; Gatekeeper will still warn).
#   NOTARY_PROFILE           optional `xcrun notarytool store-credentials` profile name; with a
#                            real CODESIGN_IDENTITY the dmg is notarized and stapled.
#   BUILD_DIR                default build-macos
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"
[[ "$(uname -s)" == Darwin ]] || { echo "build-macos.sh must run on macOS" >&2; exit 1; }

QT_PREFIX="${QT_PREFIX:-${QT_ROOT_DIR:-}}"
if [[ -z "$QT_PREFIX" ]] && command -v brew >/dev/null; then QT_PREFIX="$(brew --prefix qt 2>/dev/null || true)"; fi
[[ -n "$QT_PREFIX" && -x "$QT_PREFIX/bin/macdeployqt" ]] || {
    echo "set QT_PREFIX to a Qt 6 kit containing bin/macdeployqt" >&2; exit 1; }

ARCHS="${CMAKE_OSX_ARCHITECTURES:-$(uname -m)}"
case "$ARCHS" in
    "arm64;x86_64"|"x86_64;arm64") ARCH_LABEL=universal ;;
    *) ARCH_LABEL="$ARCHS" ;;
esac
DEPLOYMENT_TARGET="${CMAKE_OSX_DEPLOYMENT_TARGET:-12.0}"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-macos}"
DIST_DIR="$ROOT/dist"
VERSION="$(sed -nE 's/^project\(libkeeper VERSION ([0-9][0-9.]*).*/\1/p' CMakeLists.txt | head -1)"
echo "== libkeeper $VERSION, Qt from $QT_PREFIX, archs: $ARCHS"
mkdir -p "$BUILD_DIR" "$DIST_DIR"

# --- icon: packaging/icons/*.png → libkeeper.icns ----------------------------------------------
ICONSET="$BUILD_DIR/libkeeper.iconset"
rm -rf "$ICONSET"; mkdir -p "$ICONSET"
for s in 16 32 128 256 512; do
    cp "packaging/icons/libkeeper-$s.png" "$ICONSET/icon_${s}x${s}.png"
    cp "packaging/icons/libkeeper-$((s * 2)).png" "$ICONSET/icon_${s}x${s}@2x.png" 2>/dev/null ||
        sips -z $((s * 2)) $((s * 2)) "packaging/icons/libkeeper-$s.png" --out "$ICONSET/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$ICONSET" -o "$BUILD_DIR/libkeeper.icns"

# --- build -------------------------------------------------------------------------------------
GEN_ARGS=()
if command -v ninja >/dev/null; then GEN_ARGS=(-G Ninja); fi
cmake -S "$ROOT" -B "$BUILD_DIR" "${GEN_ARGS[@]}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$QT_PREFIX" \
    -DCMAKE_OSX_ARCHITECTURES="$ARCHS" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" \
    -DLIBKEEPER_ICNS="$BUILD_DIR/libkeeper.icns" \
    -DBUILD_TESTING=OFF
cmake --build "$BUILD_DIR" --target libkeeper --parallel "$(sysctl -n hw.ncpu)"

STAGE="$BUILD_DIR/stage"
rm -rf "$STAGE"; mkdir -p "$STAGE"
cmake --install "$BUILD_DIR" --prefix "$STAGE"
APP="$STAGE/libkeeper.app"
[[ -d "$APP" ]] || { echo "libkeeper.app was not installed" >&2; exit 1; }

# --- Qt frameworks + plugins (cocoa, sqlite, imageformats, tls, ...) ----------------------------
"$QT_PREFIX/bin/macdeployqt" "$APP" -always-overwrite -verbose=1
# Database drivers other than SQLite are not used; drop them (they link external client libs).
find "$APP/Contents/PlugIns/sqldrivers" -type f ! -name 'libqsqlite*' -delete 2>/dev/null || true
[[ -e "$APP/Contents/PlugIns/sqldrivers/libqsqlite.dylib" ]] || echo "WARNING: QSQLITE plugin missing"
[[ -d "$APP/Contents/Frameworks/QtPdf.framework" ]] || echo "WARNING: QtPdf.framework missing (no PDF covers)"
lipo -info "$APP/Contents/MacOS/libkeeper"

# --- signing ------------------------------------------------------------------------------------
if [[ -n "${CODESIGN_IDENTITY:-}" ]]; then
    codesign --force --deep --options runtime --timestamp --sign "$CODESIGN_IDENTITY" "$APP"
else
    codesign --force --deep --sign - "$APP"
fi
codesign --verify --deep --strict "$APP"

# --- dmg ----------------------------------------------------------------------------------------
DMG="$DIST_DIR/libkeeper-$VERSION-macos-$ARCH_LABEL.dmg"
DMG_ROOT="$BUILD_DIR/dmg"
rm -rf "$DMG_ROOT" "$DMG"; mkdir -p "$DMG_ROOT"
cp -R "$APP" "$DMG_ROOT/"
ln -s /Applications "$DMG_ROOT/Applications"
hdiutil create -volname "libkeeper $VERSION" -srcfolder "$DMG_ROOT" -ov -format UDZO "$DMG"
if [[ -n "${CODESIGN_IDENTITY:-}" ]]; then
    codesign --force --sign "$CODESIGN_IDENTITY" "$DMG"
    if [[ -n "${NOTARY_PROFILE:-}" ]]; then
        xcrun notarytool submit "$DMG" --keychain-profile "$NOTARY_PROFILE" --wait
        xcrun stapler staple "$DMG"
    fi
fi
echo "== built $DMG ($(du -h "$DMG" | cut -f1))"
