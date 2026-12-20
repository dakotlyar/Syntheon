// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Qualcomm NPU engine in the app (Phase 4d §5.1): an INpuEngine that runs the work in syntheon-npu-worker, a child
// process, over the line protocol in worker/protocol.h. The worker keeps the NPU driver's stdout noise away from the
// app and a crash in a vendor DLL (0xC0000409 was seen on Gen 6) from taking Syntheon down: the app sees the exit code
// and reports "The Qualcomm runtime stopped unexpectedly (0xC0000409)".
//
// The same driver runs the AMD NPU (Phase 4e): `amd` in the config switches the start-up, the cache and the window commands to the
// Ryzen AI path (one classify model and the LLM, a Vitis AI compile cache folder, the NPU's power mode asked for turbo and put back).
//
// Compiled on every platform so it is tested everywhere against a fake worker; makeEngine(Qualcomm) only builds a real
// one on Windows on ARM64, makeEngine(Amd) on Windows x64.

#include "tests/npu/engine/amd_power.h"
#include "tests/npu/engine/engine.h"
#include "tests/npu/runtime/runtime_security.h"

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <memory>

namespace sb::npu {

struct QualcommEngineConfig {
    QString workerPath;          // syntheon-npu-worker(.exe), next to the app
    QStringList workerArguments; // none in the product (tests: the fake worker's mode)
    QString runtimeDir;          // the pinned runtime's engine folder (<install>/qnn)
    QString geniexDir;           // <install>/geniex/lib
    QString root;                // the per-machine folders' base (tests); "" = the real one
    SecurityHost *security = nullptr;   // Windows: who may write the cache folders (null = no permission model)
    // The pinned runtime's digest for the cache key (qualcommRuntimeDigest). Empty fails closed: a key that doesn't say which
    // runtime compiled the cache would let a changed runtime reuse it.
    QString runtimeDigest;
    QProcessEnvironment environment;    // the worker's environment (tests add to it); product: workerEnvironment()
    // ---- AMD (Phase 4e)
    bool amd = false;
    QString runtimeVersion;             // the pin's version ("1.9.0"), shown in the runtime row
    CommandRunner commandRunner;        // runs xrt-smi (tests fake it)
    QString xrtSmiPath;                 // absolute; empty = the power mode can't be set, which makes the test N/A
    QString powerMarkerPath;            // amdPowerMarkerPath()
    // Linux: xrt-smi's power mode needs root, and turbo moves the rates by about 1% there, so it isn't asked for (npu.perf_request says
    // "amd:pmode-default"). Windows asks (the default mode is well under the chip's best there).
    bool requestPowerMode = true;
    // A Windows token check can't be run in a test; the fake worker doesn't make it either.
    int initTimeoutMs = 120000;
    int windowSlackMs = 240000;  // on top of a window's own length: first load, compile (60 s worst case), known answer
    int stopGraceMs = 2000;      // after Stop, before the worker is killed
};

std::unique_ptr<INpuEngine> makeQualcommEngine(const QualcommEngineConfig &config);

// Linux AMD: "" when the system has libncurses.so.6 (or neither it nor the wide build, which detection reports), else the folder of Syntheon's
// own holding a link by that name to libncursesw.so.6. `root` (tests) prefixes the system folders and the runtimes folder.
QString amdNcursesCompatFolder(const QString &root = {});
// Linux AMD: the worker's environment on top of `base`: LD_LIBRARY_PATH (the engine's folder, XRT's lib, and `ncursesFolder` when given) and
// XILINX_XRT, which XRT needs to find its files (the pinned xrt folder, next to the engine's).
QProcessEnvironment amdLinuxWorkerEnvironment(const QString &runtimePath, const QString &ncursesFolder, QProcessEnvironment base);
// Where the worker is, next to the app ("" if it isn't).
QString qualcommWorkerPath();
// The worker's environment: what Windows needs to start a process and nothing else, and PATH is System32 only, so no
// folder of ours, the runtime's or the user's is ever searched for a library by name.
QProcessEnvironment qualcommWorkerEnvironment();

// What the person is told when the worker ends without answering. exitCode as QProcess reports it; `crashed` if Qt
// says it crashed. A Windows crash code (0xC0000409) is shown in hex.
QString qualcommWorkerExitText(int exitCode, bool crashed);

} // namespace sb::npu
