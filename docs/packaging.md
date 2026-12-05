# Packaging

Release packages are built by scripts in `packaging/`, locally or by the GitHub workflow
`.github/workflows/release.yml`. All output goes to `dist/` (git-ignored; never commit binaries).
The version is `project(libkeeper VERSION x.y.z)` in `CMakeLists.txt`.

**Renamed from fb2lib.** The app was called fb2lib until it handled more than FB2. What carries over:
- **Settings:** on first start the old settings file is copied from `<config>/fb2lib/fb2lib/settings.ini` (or the Windows
  installer's `%LOCALAPPDATA%\fb2lib\sttings.ini`) to the new place, `<config>/libkeeper/libkeeper/settings.ini`.
- **Environment variables:** `FB2LIB_*` are still read when the matching `LIBKEEPER_*` one is not set (desktop:
  `FB2LIB_SETTINGS`, `FB2LIB_SMTP_PASSWORD`; web server: all of them). The web config key `fb2lib_bin` and the
  flag `--fb2lib-bin` are accepted as aliases of `libkeeper_bin` / `--libkeeper-bin`.
- **User data backups:** `fb2lib-userdata` files still import.
- **Windows installer:** it keeps the same AppId, so it upgrades an installed fb2lib.
- **Not carried over:** web sessions (cookie renamed, users sign in again) and OPDS feed ids (`urn:libkeeper:…`).
- **Databases** are unchanged.

| Platform | Script | Output |
|---|---|---|
| Linux x86_64 | `packaging/linux/build-appimage.sh` | `dist/libkeeper-<ver>-x86_64.AppImage` |
| Windows x64 | `packaging/windows/build-windows.ps1` | `dist/libkeeper-<ver>-windows-<msvc\|mingw>-x64.zip`, optional `libkeeper-<ver>-setup-<toolchain>-x64.exe` |
| macOS | `packaging/macos/build-macos.sh` | `dist/libkeeper-<ver>-macos-<arm64\|x86_64\|universal>.dmg` |

Shared assets:

- `packaging/icons/libkeeper.svg` — app icon; `libkeeper-{16..1024}.png` and `libkeeper.ico` are rendered
  from it by `packaging/icons/render-icons.py` (PyQt6; re-run after editing the SVG, commit the
  results).
- `packaging/linux/libkeeper.desktop` — desktop entry.
- `packaging/windows/libkeeper.rc.in` — exe icon + version resource (configured by CMake).
- `packaging/macos/Info.plist.in` — bundle Info.plist template (bundle id `io.github.libkeeper`).

## CMake bits

The packaging-related part of `CMakeLists.txt` is isolated after the `libkeeper` target:

- `install()` rules: `libkeeper` → `bin/` (Linux), `libkeeper.desktop` → `share/applications`,
  icons → `share/icons/hicolor/*/apps`. The dev workflow (`cmake --build build`) is unaffected.
- **Windows:** `libkeeper.exe` is a GUI-subsystem executable (`WIN32_EXECUTABLE`), so no console
  window flashes up when it is started from Explorer. A GUI-subsystem exe cannot write to the
  console it was started from, which would break the CLI mode (`--update`, `--rebuild`, ...
  print `PROGRESS`/`DONE` lines that the web server and scripts parse). Instead of patching
  `main.cpp` with `AttachConsole()` (which still misbehaves: the prompt returns immediately and
  output interleaves with it, and redirection is unreliable), the build also produces
  **`libkeeper-cli.exe`**, the same sources linked as a console program. Use `libkeeper-cli.exe` in
  scripts / Task Scheduler / the web server's config, `libkeeper.exe` for the GUI. Cost: the app
  sources are compiled twice on Windows only.
- **macOS:** `MACOSX_BUNDLE` with `packaging/macos/Info.plist.in`; the icon comes from the
  `LIBKEEPER_ICNS` cache variable (set by `build-macos.sh`). The CLI works from the bundle:
  `libkeeper.app/Contents/MacOS/libkeeper --update db.sqlite`.

## Linux: AppImage

```sh
packaging/linux/build-appimage.sh                    # system Qt (/usr)
QT_PREFIX=~/Qt/6.8.3/gcc_64 packaging/linux/build-appimage.sh
```

What it does:

1. Configures + builds the `libkeeper` target in **Release** in `build-appimage/` (Ninja if
   available). The development `build/` directory is never touched.
2. `cmake --install` into `build-appimage/AppDir` (`DESTDIR`), stripped.
3. Downloads `linuxdeploy` and `linuxdeploy-plugin-qt` (continuous builds from GitHub) into
   `packaging/.cache/` once. Without FUSE the tools run with `APPIMAGE_EXTRACT_AND_RUN=1`.
4. Bundles Qt with `linuxdeploy-plugin-qt`. Because the plugin deploys whole plugin
   directories, and a distro Qt's `imageformats/` contains dozens of KDE plugins (AVIF, HEIF,
   JXL, RAW, EXR...) with large dependencies, the script copies a curated plugin set into
   `build-appimage/qt-plugins/` and hands the plugin a qmake wrapper that reports this
   directory as `QT_INSTALL_PLUGINS`. Bundled plugins:
   - platforms: `xcb`, `wayland` (if present), `offscreen`, `minimal`; xcb GL integrations;
     Wayland shell (xdg-shell, wl-shell, qt-shell), decoration and graphics integrations
   - `sqldrivers/libqsqlite.so` (the app's database)
   - imageformats: jpeg, gif, webp, svg, ico (PNG is built into QtGui); `iconengines/svg`
   - `tls/` (OpenSSL + cert-only backends) and `networkinformation/` — deployed when the binary
     links Qt Network. It already does indirectly: `libQt6Pdf` depends on `libQt6Network`, and
     SMTP support will link it directly. `libssl`/`libcrypto` are bundled as well.
   - input methods: compose, ibus
   - platform themes are **not** bundled: the GTK3 theme drags in GTK/gdk-pixbuf/glycin and
     breaks with mismatched host GSettings schemas; the KDE theme can't be bundled. The app uses
     Qt's Fusion style. `xdgdesktopportal` is added if the chosen Qt has it.
5. **ddjvu** (DjVu covers): `DocumentFormats::ddjvuExecutable()` uses
   `QStandardPaths::findExecutable("ddjvu")`, i.e. only `PATH`. If `ddjvu` is installed on the
   build machine (`djvulibre-bin`), it is copied to `usr/bin/ddjvu` and its libraries
   (libdjvulibre, libtiff, libjpeg, ...) are bundled by linuxdeploy; an AppRun hook
   (`apprun-hooks/libkeeper-path.sh`) prepends `$APPDIR/usr/bin` to `PATH`. Disable with
   `BUNDLE_DDJVU=0`.
6. Writes `dist/libkeeper-<version>-x86_64.AppImage`.

Other environment variables: `BUILD_DIR`, `JOBS`, `CMAKE_GENERATOR`.

### Which Qt

- **System Qt (`/usr`, default)** — on the development machine (Ubuntu 26.04, Qt 6.10.2) it
  includes QtPdf, QtWayland and the OpenSSL TLS backend, and its QSQLITE plugin uses the system
  `libsqlite3`, so `LIBKEEPER_SQLITE_FUNCTIONS` stays ON (the script checks this with `readelf` and
  turns the option OFF for Qt builds with a private SQLite).
- **`~/Qt/6.10.2/gcc_64`** (online installer) currently has **no Qt PDF module**, so PDF covers
  would be compiled out. Install the "Qt PDF" add-on with the Qt Maintenance Tool to use it.

### glibc caveat

An AppImage only runs on systems whose glibc is at least as new as the one it was built on
(glibc is never bundled). An AppImage built on this machine (Ubuntu 26.04, **glibc 2.43**) runs
only on distributions with glibc ≥ 2.43 — fine for personal use, not for distribution. The
**CI build on `ubuntu-22.04` (glibc 2.35)** with the official Qt 6.8 kit is the portable one
(Debian 12, Ubuntu 22.04+, Fedora 36+, ...). The script prints the glibc baseline at the end.

### Verifying an AppImage

```sh
dist/libkeeper-*.AppImage --help                       # CLI usage (exit code 2)
dist/libkeeper-*.AppImage --rebuild /tmp/t.sqlite /some/books   # exercises QSQLITE, PDF/DjVu
QT_QPA_PLATFORM=offscreen QT_DEBUG_PLUGINS=1 timeout 5 dist/libkeeper-*.AppImage
dist/libkeeper-*.AppImage --appimage-extract           # inspect squashfs-root/
```

Note that a `settings.ini` (or the old misspelled `sttings.ini`) in the **current working directory** is used
instead of the per-user settings; run tests from a scratch directory or set `LIBKEEPER_SETTINGS`.

## Windows

Requirements (native build on Windows):

- Qt 6.8+ from the online installer: the **MSVC 2022 64-bit** or **MinGW 64-bit** kit plus the
  **Qt PDF** add-on; for MinGW also *Tools → MinGW 13.x*. CMake and Ninja from *Tools* are used
  if they are not on `PATH`.
- MSVC: Visual Studio 2022 or Build Tools 2022 with "Desktop development with C++" (the script
  imports `vcvars64.bat` via `vswhere`).
- **zlib**: Qt contains a zlib copy but does not export it to CMake, so zlib comes from
  [vcpkg](https://vcpkg.io): `git clone https://github.com/microsoft/vcpkg C:\vcpkg;
  C:\vcpkg\bootstrap-vcpkg.bat; $env:VCPKG_ROOT='C:\vcpkg'`. The script runs
  `vcpkg install zlib:x64-windows` (MSVC) or `zlib:x64-mingw-dynamic` (MinGW) into the build
  dir and copies `zlib1.dll` next to the exe. Alternatively pass `-ZlibRoot <prefix>` of a
  prebuilt zlib.
- **SQLite**: nothing to do. The official Qt's QSQLITE plugin contains SQLite, and
  `LIBKEEPER_SQLITE_FUNCTIONS` defaults to OFF on Windows (the Unicode-folded filter runs in C++).
- Optional: [Inno Setup 6](https://jrsoftware.org/isinfo.php) (`ISCC.exe`) for the installer.

```powershell
./packaging/windows/build-windows.ps1                                   # MSVC, newest C:\Qt\6.*\msvc20*_64
./packaging/windows/build-windows.ps1 -Toolchain mingw -QtDir C:\Qt\6.8.3\mingw_64
./packaging/windows/build-windows.ps1 -NoInstaller
```

Steps: Release build of `libkeeper` + `libkeeper-cli` in `build-windows-<toolchain>/`,
`cmake --install` into `stage\libkeeper`, `windeployqt --release --compiler-runtime` (excluding
non-SQLite SQL drivers, `opengl32sw`, the D3D compiler), zlib DLL, `LICENSE`, a
`libkeeper-cli.exe --help` smoke test, `Compress-Archive` to the zip, and `ISCC.exe
packaging/windows/libkeeper.iss` if found. TLS uses Qt's **schannel** backend (no OpenSSL DLLs
needed). The installer installs per-machine or per-user (asks), creates a Start-menu shortcut and
starts libkeeper in `%LOCALAPPDATA%\libkeeper` (the settings file is written to the working
directory, and Program Files is read-only).

DjVu covers on Windows: `ddjvu.exe` is not bundled; install
[DjVuLibre](https://djvu.sourceforge.net/) and add its folder to `PATH`.

## macOS

```sh
QT_PREFIX=~/Qt/6.8.3/macos packaging/macos/build-macos.sh                          # host arch
QT_PREFIX=~/Qt/6.8.3/macos CMAKE_OSX_ARCHITECTURES="arm64;x86_64" packaging/macos/build-macos.sh  # universal
CODESIGN_IDENTITY="Developer ID Application: Name (TEAMID)" NOTARY_PROFILE=libkeeper packaging/macos/build-macos.sh
```

Steps: `libkeeper.icns` from the PNGs (`iconutil`), Release build in `build-macos/`
(`CMAKE_OSX_DEPLOYMENT_TARGET` default 12.0), `cmake --install` → `libkeeper.app`, `macdeployqt`
(frameworks incl. QtPdf, cocoa/sqlite/imageformats/tls plugins; non-SQLite SQL drivers are
removed), code signing — Developer ID with hardened runtime if `CODESIGN_IDENTITY` is set,
otherwise ad-hoc (needed on Apple Silicon after macdeployqt rewrote the binaries; users must
right-click → Open the first time) — then a compressed dmg with an `/Applications` link via
`hdiutil`, notarized + stapled if `NOTARY_PROFILE` is set. A universal build needs a universal
Qt (the online-installer kit is; Homebrew's is not). zlib comes from the SDK; SQLite from Qt.

Caveats: apps started from Finder get a minimal `PATH`, so a Homebrew `ddjvu` is not found
(DjVu covers missing unless libkeeper is started from a terminal); settings are stored in the
per-user config folder (`QStandardPaths::AppConfigLocation`), so the working directory (`/` from
Finder) does not matter.

## CI: `.github/workflows/release.yml`

Triggered by `v*` tags and manually (`workflow_dispatch`). Qt is installed with
`jurplel/install-qt-action@v4` (Qt 6.8.3 + `qtpdf`), which sets `QT_ROOT_DIR`:

- **linux** (`ubuntu-22.04`): apt packages (Ninja, zlib, FUSE 2, xcb/wayland runtime libs,
  `djvulibre-bin` for bundling ddjvu), `build-appimage.sh` with `QT_PREFIX=$QT_ROOT_DIR`, smoke
  test (`--help`, offscreen GUI start), upload.
- **windows** (`windows-latest`): MSVC kit, Inno Setup via Chocolatey, `build-windows.ps1`
  (zlib from the runner's preinstalled vcpkg, `VCPKG_INSTALLATION_ROOT`), upload zip + setup.
- **macos** (`macos-latest`): universal build (`arm64;x86_64`), optional signing identity from
  the `MACOS_CODESIGN_IDENTITY` secret (importing the certificate into a keychain is left as
  an extra step), upload dmg.
- **release** (tags only): publishes the GitHub release with all artifacts. Its text comes from
  `packaging/release-notes.sh <tag>`: `docs/releases/<tag>.md` if that file exists, else the commit
  subjects since the previous tag, followed by the downloads table, the Docker image and the
  full-changelog link. To release: write `docs/releases/vX.Y.Z.md` (optional), bump the version in
  `CMakeLists.txt` and `web/Cargo.toml`, then push the tag. Preview: `packaging/release-notes.sh vX.Y.Z`.

The Docker image of the web server is built by `.github/workflows/docker.yml` on the same tags.
