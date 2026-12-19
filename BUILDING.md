# Building Syntheon

Requirements: CMake 3.25+, Ninja, a C++20 compiler (MSVC 2022 or GCC 11+),
Python 3 (packaging scripts) and **Qt 6.12.0** (pinned in `CMakePresets.json`;
the official binaries from `aqtinstall` are what CI uses).

The first configure downloads the pinned compression libraries (zlib, zstd,
LZ4, liblzma; `cmake/ThirdParty.cmake` has the versions, URLs and SHA-256
hashes) into the build tree (`_deps/`), so it needs network access once per
build tree. `FETCHCONTENT_BASE_DIR` moves that folder elsewhere; it holds the
libraries' build folders too, so give each build tree its own. The configure
also writes `<build>/THIRD-PARTY-NOTICES.txt` (`cmake/ThirdPartyNotices.cmake`),
which the app embeds (Settings > Licenses) and every package installs beside
`LICENSE.txt`. A new third-party library follows the same pattern: pin it in
`cmake/ThirdParty.cmake` (URL + SHA-256, static, its warnings off) and add its
license with `syntheon_add_notice()`. The code bundled inside Qt (PCRE2,
HarfBuzz, libpng, libjpeg, md4c, double-conversion, …) and, on Linux, ICU get
their sections from Qt's own SBOM (`<Qt>/sbom/*.spdx.json`, `cmake/QtNotices.cmake`),
with license texts from `packaging/licenses/`. The `third_party_notices` CTest
checks the file against a hand-kept list of the components Syntheon ships
(each section and a phrase of its license text); it doesn't inspect the
deployed files, so a new shipped component needs its line in
`tests/CMakeLists.txt` too.

The build also compiles **OpenSSL 3.5.9** (libcrypto, static; `cmake/OpenSSL.cmake`)
with its own Perl `Configure`, so it needs **Perl** (on Windows a native one,
such as Strawberry Perl, not MSYS/Git's), `make` or `nmake`, and on Windows x64
**NASM** on `PATH`, on Windows ARM64 **clang-cl** on `PATH` (Visual Studio's
"C++ Clang tools", `<VS>/VC/Tools/Llvm/x64/bin`). It is installed into
`SYNTHEON_OPENSSL_ROOT` (default `<build>/openssl`) with a stamp of everything
that went into it; a later configure that finds a matching stamp reuses it
(that is how CI caches it). Windows builds of OpenSSL are release-CRT (`/MD`) only.

## Presets

`CMakePresets.json` has two families:

| Preset | Developer hooks | Tests | For |
|---|---|---|---|
| `linux-x64-debug`, `linux-x64-release`, `windows-x64-debug`, `windows-x64-release` | **on** | on | day-to-day work and CI |
| `linux-x64-package`, `windows-x64-package`, `linux-arm64-cross`, `windows-arm64-cross` | **off** | off | what ships |

The *developer hooks* are the `SYNTHEON_SMOKE`, `SYNTHEON_TOUR*`,
`SYNTHEON_STUB_SCALE`, `SYNTHEON_DATA_DIR`, `SYNTHEON_SETTINGS_FILE`,
`SYNTHEON_NO_ELEVATION` and `SYNTHEON_CPU_FAKE_THROTTLE` environment
variables, the screenshot tour and a few test-only functions.
`SYNTHEON_STUB_SCALE` (and the smoke run's 0.03) also shortens the real CPU
test's windows, so its numbers are then meaningless;
`SYNTHEON_CPU_FAKE_THROTTLE=<stage>` (e.g. `xz compress`) fakes a falling clock
in that measurement so the throttling flag and note can be checked. They are compiled out when `SYNTHEON_DEV_HOOKS=OFF`
(packaging presets); the CI packaging jobs prove it with
`packaging/checks/no-dev-hooks.sh` / `.ps1`. Tests need the hooks, so
configuring tests without them is an error.

**Screenshots.** `SYNTHEON_TOUR=<folder> SYNTHEON_TOUR_GALLERY=1 Syntheon` walks every screen and state (the Test page
with nothing picked, picked and blocked, the options sheet, the busy dialog's three states, the running, held, stopped and
finished screens, Results in four shapes and two test pages, History, Compare with two and three runs, System, Settings,
Welcome and each dialog) at 760x560, 1100x720 and 1280x800, light and dark, and saves
`<scene>-<width>x<height>-<light|dark>.png`. It shows a made-up PC with made-up runs, so the pictures are safe to publish;
run it with a throwaway `HOME` and `QT_QPA_PLATFORM=offscreen`, never on a real profile. The README's pictures come from it.
Without `SYNTHEON_TOUR_GALLERY`, `SYNTHEON_TOUR=<folder>` takes one picture of each section; `SYNTHEON_TOUR_SECTIONS`,
`_SIZE`, `_SELECT`, `_SEED`, `_RESULTS`, `_HISTORY`, `_BUSY`, `_DIALOG` and the other `SYNTHEON_TOUR_*` variables in
`src/app/screenshot_tour.cpp` set up a single state.

`QT_ROOT_DIR` must point at the Qt prefix (CI's `install-qt-action` sets it).
A local `CMakeUserPresets.json` (gitignored) can set `CMAKE_PREFIX_PATH`
instead.

## Linux x64

```sh
cmake --preset linux-x64-release
cmake --build --preset linux-x64-release
ctest --preset linux-x64-release           # QT_QPA_PLATFORM=offscreen
SYNTHEON_SMOKE=1 QT_QPA_PLATFORM=offscreen build/linux-x64-release/bin/Syntheon
```

Never start a dev build without `SYNTHEON_SMOKE=1` (or `SYNTHEON_NO_ELEVATION=1`)
unless you want the polkit prompt: it runs `pkexec` on the helper next to the binary.

### The AppImage

```sh
cmake --preset linux-x64-package && cmake --build --preset linux-x64-package
cmake --install build/linux-x64-package --prefix stage
python3 packaging/linux/make-appdir.py --install-tree stage --appdir AppDir --qt "$QT_ROOT_DIR" \
    --qml-root src/app/qml --qml-scanner "$QT_ROOT_DIR/libexec/qmlimportscanner"
python3 packaging/checks/elf-check.py AppDir --arch x86_64
bash packaging/linux/make-appimage.sh AppDir Syntheon-x86_64.AppImage x86_64
```

`make-appdir.py` walks `readelf` NEEDED entries (it does not use linuxdeploy),
bundles Qt, its plugins and QML imports and everything they need except the
system libraries in `packaging/linux/excludelist.txt`. `AppRun` runs
`usr/libexec/syntheon-helper` when started with `--syntheon-helper` (root
re-executes the AppImage through `pkexec`). `elf-check.py` checks the machine
type, that every library is bundled or a system library, and that no symbol is
newer than the architecture's floor: glibc 2.35 and jammy's libstdc++ on x64, glibc 2.39 and noble's on ARM64. The tools are downloaded by
`make-appimage.sh` and checked against pinned SHA-256 sums.

## Windows x64

From a Visual Studio x64 developer prompt:

```powershell
cmake --preset windows-x64-package "-DSYNTHEON_CRT_DIRS=$(./packaging/windows/find-crt.ps1 -Arch x64)"
cmake --build --preset windows-x64-package
cmake --install build/windows-x64-package --prefix stage
./packaging/windows/deploy.ps1 -Stage stage -HostQt $env:QT_ROOT_DIR
./packaging/checks/pe-check.ps1 -Tree stage -Arch x64
iscc packaging\windows\syntheon.iss /DAppVersion=0.4.3 /DArch=x64 /DSourceDir=$PWD\stage /DOutputDir=$PWD\out
wix build -arch x64 -d Version=0.4.3 -d SourceDir=$PWD\stage -d IconPath=$PWD\assets\syntheon.ico -d "UpgradeCode={5E2C6D1B-8B1A-4C3E-9F55-0A6B2D7E4C11}" -o out\Syntheon-windows-x64.msi packaging\windows\wix\Package.wxs
```

The C and C++ runtime ships next to the exe (`SYNTHEON_CRT_DIRS`), so neither
installer needs a redistributable. The exe embeds a manifest asking for
administrator rights. The Inno installer reuses the Python SynBench's AppId, so
it upgrades that install, which moves it to `Program Files\Syntheon`
(`[InstallDelete]` removes `Program Files\SynBench` with the Python leftovers in
it). The MSI version is `X.Y.Z` (`0.4.3`); everything else shows
`0.4.3`. `packaging/windows/test-install.ps1` is the silent
install / launch / uninstall / upgrade test CI runs.

## Cross builds (ARM64)

CI never runs ARM code. Everything is compiled, deployed and **statically
checked** (`pe-check.ps1`, `elf-check.py`); Windows ARM64 is then validated by
hand on a Snapdragon machine, and the Linux ARM64 AppImage is a CI artifact only.

### Windows ARM64 (on an x64 Windows machine)

1. Install the host Qt (`win64_msvc2022_64`) and the target Qt
   (`win64_msvc2022_arm64_cross_compiled`), the same 6.12.x, with `aqt`.
2. Open an `amd64_arm64` developer prompt (`vcvarsall.bat amd64_arm64`).
3. ```powershell
   cmake --preset windows-arm64-cross -DQT_HOST_PATH=<host Qt> -DCMAKE_PREFIX_PATH=<target Qt> `
         "-DSYNTHEON_CRT_DIRS=$(./packaging/windows/find-crt.ps1 -Arch arm64)"
   cmake --build --preset windows-arm64-cross
   cmake --install build/windows-arm64-cross --prefix stage
   ./packaging/windows/deploy.ps1 -Stage stage -HostQt <host Qt> -TargetQt <target Qt>
   ./packaging/checks/pe-check.ps1 -Tree stage -Arch arm64
   ```
   `deploy.ps1` runs the host `windeployqt` with `--qtpaths` of the target Qt.
4. The Inno and MSI steps are the x64 ones with `/DArch=arm64` and `-arch arm64`
   (and the other `UpgradeCode`); both tools are x64 programs.

### The NPU worker (Windows ARM64)

`syntheon-npu-worker.exe` is the program that runs the Snapdragon X NPU test.
Syntheon starts it as a child process and talks to it over standard input and
output, one JSON line at a time (`src/tests/npu/worker/worker_main.cpp` lists
the messages). It has no Qt in it, and nothing from ONNX Runtime or GenieX is
linked: those load at run time from the runtime folder the app installed
(see "The NPU test" in the README), and only their public C headers are
compiled in.

It is built only when the target is Windows on ARM64, so the
`windows-arm64-cross` steps above produce it with no extra step, and the x64
and Linux builds simply don't have it. `cmake --install` puts it next to
`Syntheon.exe`, so it lands in the setup program and the MSI with the rest of
the staged tree. It is linked with `/DEPENDENTLOADFLAG:0xA00`, so Windows finds
its imports only in System32 and its own folder; CI checks that with
`packaging/checks/pe-loadflags.py`, and `packaging/checks/windows-static-checks.ps1` fails
the ARM64 tree if the exe is missing. Like the rest of the ARM64 build it is
only checked statically in CI, never run there: it needs a hand test on a
Snapdragon X PC.

### Linux ARM64 (on Ubuntu 24.04)

**Floor: glibc 2.39 (Ubuntu 24.04 or newer).** The official Qt 6.12 `gcc_arm64`
build needs glibc 2.38 and libstdc++ 3.4.32, so it cannot link against Ubuntu
22.04; the ARM64 sysroot is therefore 24.04 "noble", with GCC 13 (the same
libstdc++). Linux x64 stays on 22.04 / glibc 2.35.

```sh
sudo apt-get install g++-aarch64-linux-gnu binutils-aarch64-linux-gnu mmdebstrap
bash packaging/linux/make-sysroot.sh sysroot-arm64          # noble arm64 -dev packages, no qemu (runs mmdebstrap via sudo)
aqt install-qt linux desktop 6.12.0 linux_gcc_64             # host Qt
aqt install-qt linux_arm64 desktop 6.12.0 linux_gcc_arm64   # target Qt
cmake --preset linux-arm64-cross -DSYNTHEON_SYSROOT=$PWD/sysroot-arm64 -DSYNTHEON_TARGET_QT=<target Qt> \
      -DQT_HOST_PATH=<host Qt> -DCMAKE_PREFIX_PATH=<target Qt>
cmake --build --preset linux-arm64-cross && cmake --install build/linux-arm64-cross --prefix stage
python3 packaging/linux/make-appdir.py --install-tree stage --appdir AppDir --qt <target Qt> \
    --qml-root src/app/qml --qml-scanner <host Qt>/libexec/qmlimportscanner \
    --cross-prefix aarch64-linux-gnu- --sysroot sysroot-arm64
python3 packaging/checks/elf-check.py AppDir --arch aarch64 --cross-prefix aarch64-linux-gnu-
bash packaging/linux/make-appimage.sh AppDir Syntheon-aarch64.AppImage aarch64
```

The sysroot is cached in CI by a hash of `packaging/linux/linux-arm64-sysroot.txt`
and the scripts. `elf-check.py` takes its limits per architecture (x86_64:
glibc 2.35; aarch64: glibc 2.39, GLIBCXX_3.4.33, CXXABI_1.3.15).

## CI

`.github/workflows/ci.yml` builds, tests and smoke-launches both OSes, then
the packaging and cross jobs and a lint job. `release.yml` runs it for a tag
`v<VERSION>` and opens a **draft** release with five files (the Linux ARM64
AppImage stays an artifact). `sysroot-arm64.yml` pre-warms the sysroot cache.

### QML lint

Any qmllint warning fails the linux-x64 job. To run the same check locally on
a configured build (here `<build>`):

```sh
cmake --build <build> --target all_qmllint_json
<Qt>/bin/qmllint -I <build>/src/app -I <build>/tests/qml -I <Qt>/qml \
    --json <build>/tests_qml_qmllint.json tests/qml/*.qml
python3 packaging/checks/qmllint-gate.py <build>/syntheon_ui_qmllint.json <build>/tests_qml_qmllint.json
```

The gate reads qmllint's JSON reports because qmllint 6.12's text output
(`all_qmllint`) leaves out some of the warnings it counts. Delegates use
`pragma ComponentBehavior: Bound` and `required` properties, and every access
to another object's property is qualified with its id.

## Tools

`tools/cpu-repeatability.py` checks how repeatable the CPU or RAM test is
(Phase 2 and Phase 3 design §14.3: the gate is a CV of the test's score of at
most 3% over 5 runs; for RAM there is no MLC cross-check, D19). It reads a
history read-only (Python 3, standard library only) and prints each run's
score, group sub-scores, main metrics and conditions, then the CVs (CPU: the
score, the seven groups and the single-thread mark; RAM: the score, its three
groups and every scored metric, flagging runs below 90% huge pages):

```sh
# the last 5 scored CPU results (same test and formula version as the newest)
python3 tools/cpu-repeatability.py ~/.local/share/Syntheon/syntheon.db
# Windows: %LOCALAPPDATA%\Syntheon\syntheon.db; or the folder set in Settings
python3 tools/cpu-repeatability.py <syntheon.db> -n 10 --limit 2
python3 tools/cpu-repeatability.py <syntheon.db> --runs 12,13,15
# the RAM test's
python3 tools/cpu-repeatability.py <syntheon.db> --test ram
```

Exit code 0 when every CV is within the limit, 1 when one isn't (or there is
too little to compare), 2 for a usage or database problem. It opens the
history read-only and never modifies it, so it's safe while Syntheon is open.
The history is in WAL mode, so when Syntheon isn't running SQLite may leave a
`syntheon.db-shm` file (and an empty `syntheon.db-wal`) next to it; they hold
no data, and Syntheon reuses them. CTest runs it on
generated histories (`cpu_repeatability_tool`).

## Version

`VERSION` holds `X.Y.Z` (semver, currently `0.4.3`). Dev builds show
`-dev+<sha>`; packaging presets set `SYNTHEON_RELEASE_BUILD=ON`, which drops
it. The Windows file version is `X.Y.Z.0` and the MSI version `X.Y.Z`.
