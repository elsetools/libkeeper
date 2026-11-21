#!/usr/bin/env bash
# Build dist/libkeeper-<version>-x86_64.AppImage (see docs/packaging.md).
#
# Environment:
#   QT_PREFIX      Qt installation to build against and bundle. Default: /usr (the distribution
#                  Qt, which has QtPdf). An online-installer kit such as ~/Qt/6.10.2/gcc_64 works
#                  too, but only if the "Qt PDF" add-on is installed there (otherwise PDF covers
#                  are compiled out). Must contain bin/qmake6, bin/qmake or libexec/qmake6.
#   BUILD_DIR      Release build dir (default: build-appimage). The dev build/ is never touched.
#   BUNDLE_DDJVU   1 (default) bundles /usr/bin/ddjvu + djvulibre for DjVu covers if present; 0 skips.
#   JOBS           Parallel build jobs (default: nproc).
#   CMAKE_GENERATOR  Passed through to cmake (Ninja is used automatically if installed).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"

QT_PREFIX="${QT_PREFIX:-/usr}"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-appimage}"
APPDIR="$BUILD_DIR/AppDir"
CACHE_DIR="$ROOT/packaging/.cache"
DIST_DIR="$ROOT/dist"
BUNDLE_DDJVU="${BUNDLE_DDJVU:-1}"
JOBS="${JOBS:-$(nproc)}"
ARCH="$(uname -m)"

VERSION="$(sed -nE 's/^project\(libkeeper VERSION ([0-9][0-9.]*).*/\1/p' CMakeLists.txt | head -1)"
[[ -n "$VERSION" ]] || { echo "cannot read project(VERSION) from CMakeLists.txt" >&2; exit 1; }

# --- qmake of the chosen Qt (linuxdeploy-plugin-qt asks it for the plugin/lib dirs) ---------
QMAKE_BIN=""
for candidate in "$QT_PREFIX/bin/qmake6" "$QT_PREFIX/bin/qmake" "$QT_PREFIX/lib/qt6/bin/qmake" \
                 "$QT_PREFIX/lib/$ARCH-linux-gnu/qt6/bin/qmake"; do
    if [[ -x "$candidate" ]] && "$candidate" -query QT_VERSION 2>/dev/null | grep -q '^6\.'; then
        QMAKE_BIN="$candidate"; break
    fi
done
[[ -n "$QMAKE_BIN" ]] || { echo "no Qt 6 qmake found under QT_PREFIX=$QT_PREFIX" >&2; exit 1; }
QT_LIBS="$("$QMAKE_BIN" -query QT_INSTALL_LIBS)"
QT_PLUGINS="$("$QMAKE_BIN" -query QT_INSTALL_PLUGINS)"
echo "== libkeeper $VERSION, Qt $("$QMAKE_BIN" -query QT_VERSION) from $QT_PREFIX ($QMAKE_BIN)"

# --- tools --------------------------------------------------------------------------------
mkdir -p "$CACHE_DIR" "$DIST_DIR"
fetch() {  # fetch <file> <url>
    if [[ ! -x "$CACHE_DIR/$1" ]]; then
        echo "== downloading $1"
        curl -fL --retry 3 -o "$CACHE_DIR/$1.part" "$2"
        mv "$CACHE_DIR/$1.part" "$CACHE_DIR/$1"
        chmod +x "$CACHE_DIR/$1"
    fi
}
fetch "linuxdeploy-$ARCH.AppImage" \
    "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-$ARCH.AppImage"
fetch "linuxdeploy-plugin-qt-$ARCH.AppImage" \
    "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-$ARCH.AppImage"
export PATH="$CACHE_DIR:$PATH"            # linuxdeploy finds its plugins on PATH
# No FUSE (containers, CI): let the tool AppImages self-extract instead of mounting.
if ! { [[ -e /dev/fuse ]] && ldconfig -p 2>/dev/null | grep -q 'libfuse\.so\.2'; }; then
    export APPIMAGE_EXTRACT_AND_RUN=1
fi

# LIBKEEPER_SQLITE_FUNCTIONS needs Qt's QSQLITE plugin to use the system libsqlite3 (distro Qt);
# the official Qt builds have a private SQLite copy, so switch it off for them.
SQLITE_FUNCTIONS=OFF
if readelf -d "$QT_PLUGINS/sqldrivers/libqsqlite.so" 2>/dev/null | grep -q 'NEEDED.*libsqlite3'; then
    SQLITE_FUNCTIONS=ON
fi
echo "== LIBKEEPER_SQLITE_FUNCTIONS=$SQLITE_FUNCTIONS"

# --- configure + build + install -----------------------------------------------------------
GEN_ARGS=()
if [[ -z "${CMAKE_GENERATOR:-}" ]] && command -v ninja >/dev/null; then GEN_ARGS=(-G Ninja); fi
cmake -S "$ROOT" -B "$BUILD_DIR" "${GEN_ARGS[@]}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$QT_PREFIX" \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_TESTING=OFF \
    -DLIBKEEPER_SQLITE_FUNCTIONS="$SQLITE_FUNCTIONS"
cmake --build "$BUILD_DIR" --target libkeeper --parallel "$JOBS"
rm -rf "$APPDIR"
DESTDIR="$APPDIR" cmake --install "$BUILD_DIR" --strip
# appimagetool wants a PNG as .DirIcon; with the scalable SVG present linuxdeploy would pick it.
rm -rf "$APPDIR/usr/share/icons/hicolor/scalable"

BIN="$APPDIR/usr/bin/libkeeper"
ldd "$BIN" | grep -q 'libQt6Pdf' || echo "WARNING: libkeeper is not linked against QtPdf (PDF covers disabled)"
LINKS_NETWORK=0
ldd "$BIN" | grep -q 'libQt6Network' && LINKS_NETWORK=1

# --- optional: ddjvu (DjVu covers; DocumentFormats::ddjvuExecutable() searches PATH) --------
EXTRA_EXECUTABLES=()
if [[ "$BUNDLE_DDJVU" == 1 ]] && DDJVU="$(command -v ddjvu)"; then
    install -Dm755 "$DDJVU" "$APPDIR/usr/bin/ddjvu"
    EXTRA_EXECUTABLES=(--executable "$APPDIR/usr/bin/ddjvu")
    echo "== bundling $DDJVU"
fi
# AppRun hook: put the bundled usr/bin on PATH so QStandardPaths::findExecutable("ddjvu") sees it.
mkdir -p "$APPDIR/apprun-hooks"
cat > "$APPDIR/apprun-hooks/libkeeper-path.sh" <<'EOF'
# libkeeper: bundled helper tools (ddjvu) come first on PATH.
export PATH="$APPDIR/usr/bin${PATH:+:$PATH}"
EOF

# --- Qt plugin selection ----------------------------------------------------------------------
# linuxdeploy-plugin-qt deploys whole plugin directories (imageformats, ...). A distro Qt has
# dozens of third-party image plugins there (KDE kimageformats: avif/heif/jxl/raw/exr...) that
# would drag in large libraries, so we point the plugin at a curated copy of the plugin dir via
# a qmake wrapper that reports it as QT_INSTALL_PLUGINS.
CURATED="$BUILD_DIR/qt-plugins"
rm -rf "$CURATED"; mkdir -p "$CURATED"
copy_plugins() {  # copy_plugins <subdir> <glob>...
    local sub="$1"; shift
    [[ -d "$QT_PLUGINS/$sub" ]] || return 0
    mkdir -p "$CURATED/$sub"
    local g f
    for g in "$@"; do
        for f in "$QT_PLUGINS/$sub"/$g; do [[ -e "$f" ]] && cp -L "$f" "$CURATED/$sub/"; done
    done
    return 0
}
copy_plugins platforms libqxcb.so libqwayland*.so libqoffscreen.so libqminimal.so
copy_plugins xcbglintegrations '*.so'
copy_plugins wayland-decoration-client '*.so'
copy_plugins wayland-graphics-integration-client '*.so'
copy_plugins wayland-shell-integration libxdg-shell.so libwl-shell-plugin.so libqt-shell.so
copy_plugins platforminputcontexts libcomposeplatforminputcontextplugin.so libibusplatforminputcontextplugin.so
copy_plugins imageformats libqjpeg.so libqpng.so libqgif.so libqwebp.so libqsvg.so libqico.so
copy_plugins iconengines libqsvgicon.so
copy_plugins sqldrivers libqsqlite.so
copy_plugins tls libqopensslbackend.so libqcertonlybackend.so
copy_plugins networkinformation libqnetworkmanager.so libqglib.so
# Platform themes are left out on purpose: the GTK3 theme drags in GTK/gdk-pixbuf/glycin and
# misbehaves with mismatched host GSettings schemas; the KDE one cannot be bundled. Qt falls
# back to the Fusion style. Exception: the xdg-desktop-portal theme (native file dialogs in
# sandboxes) is light, so it is deployed if this Qt has it.
copy_plugins platformthemes libqxdgdesktopportal.so

QMAKE_WRAPPER="$BUILD_DIR/qmake-wrapper"
cat > "$QMAKE_WRAPPER" <<EOF
#!/usr/bin/env bash
# Generated by build-appimage.sh: the real qmake, but with a curated QT_INSTALL_PLUGINS.
if [[ "\$*" == "-query" ]]; then
    "$QMAKE_BIN" -query | sed -E 's|^(QT_INSTALL_PLUGINS(/[a-z]+)?):.*|\1:$CURATED|'
elif [[ "\$1" == "-query" && "\$2" == QT_INSTALL_PLUGINS* ]]; then
    echo "$CURATED"
else
    exec "$QMAKE_BIN" "\$@"
fi
EOF
chmod +x "$QMAKE_WRAPPER"

export QMAKE="$QMAKE_WRAPPER"
export LD_LIBRARY_PATH="$QT_LIBS${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# Plugins outside the default set of linuxdeploy-plugin-qt.
EXTRA_PLATFORM_PLUGINS="libqoffscreen.so;libqminimal.so"
for p in "$CURATED"/platforms/libqwayland*.so; do
    [[ -e "$p" ]] && EXTRA_PLATFORM_PLUGINS+=";$(basename "$p")"
done
export EXTRA_PLATFORM_PLUGINS
EXTRA_QT_MODULES="svg"
[[ -d "$CURATED/wayland-shell-integration" ]] && EXTRA_QT_MODULES+=";waylandcompositor"
if [[ "$LINKS_NETWORK" == 1 ]]; then
    EXTRA_QT_MODULES+=";network"       # tls/ backends (OpenSSL) for SMTP
fi
export EXTRA_QT_MODULES
export EXTRA_QT_PLUGINS="iconengines;platforminputcontexts"
[[ "$LINKS_NETWORK" == 1 ]] && EXTRA_QT_PLUGINS+=";tls;networkinformation"
[[ -e "$CURATED/platformthemes/libqxdgdesktopportal.so" ]] && EXTRA_QT_PLUGINS+=";platformthemes"

# --- AppDir + AppImage -------------------------------------------------------------------------
OUT="$DIST_DIR/libkeeper-$VERSION-$ARCH.AppImage"
rm -f "$OUT"
export LINUXDEPLOY_OUTPUT_VERSION="$VERSION"
export LDAI_OUTPUT="$OUT"          # linuxdeploy-plugin-appimage output name
export OUTPUT="$OUT"               # older plugin-appimage releases
"$CACHE_DIR/linuxdeploy-$ARCH.AppImage" \
    --appdir "$APPDIR" \
    --desktop-file "$APPDIR/usr/share/applications/libkeeper.desktop" \
    "${EXTRA_EXECUTABLES[@]}" \
    --plugin qt \
    --output appimage

# Sanity checks of the bundle.
for f in usr/plugins/sqldrivers/libqsqlite.so usr/plugins/platforms/libqxcb.so; do
    [[ -e "$APPDIR/$f" ]] || echo "WARNING: $f missing from the AppDir"
done
if ldd "$BIN" | grep -q libQt6Pdf && ! ls "$APPDIR"/usr/lib/libQt6Pdf.so* >/dev/null 2>&1; then
    echo "WARNING: libQt6Pdf not bundled"
fi
echo "== built $OUT ($(du -h "$OUT" | cut -f1))"
echo "   glibc baseline: $(ldd --version | head -1 | grep -oE '[0-9]+\.[0-9]+$') (the AppImage needs this glibc or newer)"
