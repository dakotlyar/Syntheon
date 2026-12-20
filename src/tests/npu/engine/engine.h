// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The NPU engine interface (Phase 4c design §4.1, verbatim). One `INpuEngine`
// wraps one vendor's runtime; implementations dlopen/LoadLibrary the
// USER-INSTALLED vendor runtime at run time (never bundled, never linked —
// P-VENDOR) and drive inference through a hand-written C shim, so no vendor
// header or .lib is ever compiled in.
#include <QByteArray>
#include <QString>
#include <QVector>
#include <functional>
#include <map>
#include <memory>

#include <cstdint>

namespace sb::npu {

class SecurityHost;

// QNN runs only on Windows-on-ARM (design N4, mirrored from detect.cpp's
// qualcommSupported()). Single source of truth: the QNN translation unit and
// makeEngine() (engine_null.cpp) both key off this macro, so the Qualcomm
// branch can't drift between the two. Defined here — the shared interface
// header every engine translation unit and tst_npu_engine.cpp already include —
// so the gate is visible everywhere it is needed without a second include
// (the macro must not be a private detail of engine_dlopen.h).
#if defined(Q_OS_WIN) && (defined(Q_PROCESSOR_ARM_64) || defined(_M_ARM64))
#  define SYNTHEON_NPU_QNN_AVAILABLE 1
#endif
// The Ryzen AI engine (Phase 4e) runs on Windows x64 and Linux x64 (the worker's AMD path).
#if (defined(Q_OS_WIN) && !(defined(Q_PROCESSOR_ARM_64) || defined(_M_ARM64))) || (defined(Q_OS_LINUX) && (defined(Q_PROCESSOR_X86_64) || defined(__x86_64__)))
#  define SYNTHEON_NPU_AMD_AVAILABLE 1
#endif

// One vendor backend. Implementations dlopen/LoadLibrary the USER-INSTALLED
// vendor runtime (never bundled, never linked — P-VENDOR) and resolve a
// hand-written C shim; no vendor header or .lib is compiled in.
enum class EngineVendor { Intel, Amd, Qualcomm, Null };

// One file of a model as the pack's manifest pins it. `name` is the bare file name inside the model's folder.
struct PinnedFile {
    QString name;
    qint64 size = 0;
    QString sha256;   // 64 lower-case hex
};

struct LoadedModel {
    QString name;      // "resnet50-int8", "yolov8n-int8", "llm-1b-int4"
    QString precision; // "INT8" / "INT4" / "FP16" (text, for display + model.<w> metrics)
    QString path;      // the verified model file(s) on disk
    // The per-model cache DIRECTORY (<cacheRoot>/npu-models/<pack>/<model>/1/),
    // holding every file of the model (Phase 4c §5.1). A stateful LLM is
    // multi-file (openvino_model.xml/.bin + tokenizer), so `path` alone can't
    // name the whole model; the LLM decoder is found by name inside `dir`.
    // Empty when the engine has no directory (classify/detect use `path`).
    QString dir;
    // The model's files as the manifest pins them (size and SHA-256), first file first. Filled for every vendor; only the
    // Qualcomm engine uses it, to copy them into the administrator-only folder and to name its compile cache.
    QVector<PinnedFile> files;
    // Zero-byte files the model's folder must have (names relative to it); the staged copy creates them (Phase 4e).
    QStringList emptyFiles;
};

// One inference's outcome, for the correctness sentinel (§2).
struct Inference {
    double seconds = 0.0;   // wall-clock for this batch (excl. first-load compile)
    std::int64_t units = 0; // images processed, or tokens generated
    std::int64_t valid = 0; // sanity check: output shape + all-finite (vision, once per window) / tokens > 0 (LLM)
    // llm only: the time from the prompt to the first generated token, in
    // seconds (0 = not measured). The workload reports it as the `llm.ttft`
    // metric (§9, reported, not scored); the real-vendor engines fill it during
    // validation (4c-5), the null engine reports a deterministic sane value now.
    double ttftSeconds = 0.0;
    // The CPU time the engine's process used over this window, in cores (CPU seconds / wall seconds). -1 = the engine doesn't
    // measure it (it runs inside Syntheon's own process), and the workload loop measures the process itself.
    double cpuCores = -1.0;
};

// What the test knows that an engine may need and `init()` doesn't carry (Phase 4d §5). Every field has a harmless
// default; the Intel, AMD and null engines ignore it (setContext() does nothing by default).
struct EngineContext {
    QString deviceName;           // the NPU's name from the snapshot ("Snapdragon(R) X Elite - X1E78100 - ... NPU")
    QString driverVersion;        // the NPU driver's version, "" if unknown
    QString pciId;                // the NPU's PCI id from the snapshot ("1022:17f0"); AMD's compile cache is keyed by it
    // All three models, by workload id ("classify", "detect", "llm"): the Qualcomm worker opens the LLM at init, so the
    // test can be N/A before any image window runs.
    std::map<QString, LoadedModel> models;
    // Dev-hooks builds only (SYNTHEON_NPU_LLM_BASIS=decode): count the LLM rate as decode-only (§13.8). Always false in
    // a release build.
    bool decodeBasis = false;
    // Polled by an engine's own long steps (copying and checking the model files, starting its worker): true means the person
    // pressed Stop. Empty = never.
    std::function<bool()> cancelled;
    // Told what a long step of the engine's start-up is now ("Checking the models", "Loading the engine"), so the page doesn't look
    // hung while 750 MB are copied and hashed. Empty = nobody listens.
    std::function<void(const QString &)> onStage;
    // Copy the models into the administrator-only tree and read only the copies (Phase 4d §14.3 S4): on for an elevated app (Windows),
    // where the data folder is writable by programs that aren't. Linux isn't elevated and reads the data folder directly (so does a
    // test that doesn't ask). The Qualcomm engine always copies and ignores these three.
    bool stageModels = false;
    SecurityHost *security = nullptr;   // who may write the per-machine folders (Windows); null = no permission model
    QString machineRoot;                // replaces the per-machine base (tests); "" = the real one
};

class INpuEngine {
public:
    virtual ~INpuEngine() = default;
    virtual QString backendName() const = 0;      // "openvino-npu" / "amd-npu" / "qualcomm-npu" / "null"
    virtual QString runtimeVersion() const = 0;   // resolved from the loaded module, "" if unknown
    // Load the runtime and the given model; report the first error that occurs.
    // Returns false + sets *error on any failure; must never throw.
    virtual bool init(const LoadedModel &model, QString *error) = 0;
    // Run one measurement window (5 s) of the named workload against `model`;
    // append to *out. Returns false only on a real failure (not cancel). The
    // optional `cancelled` predicate is polled between inferences so a Stop can
    // break the loop early (P-STOP ≤ 250 ms); a clean break still returns true
    // with `out.seconds` set to the actual elapsed span.
    virtual bool runWindow(const QString &workload, const LoadedModel &model,
                           Inference &out, QString *error,
                           const std::function<bool()> &cancelled = {}) = 0;

    // Optional, called before init(). Default: nothing.
    virtual void setContext(const EngineContext &) {}
    // After a failed init(): non-empty means the NPU test can't run on this PC at all, and is the user's text for the
    // N/A (not "the runtime failed to load"). Default: "".
    virtual QString notAvailableReason() const { return {}; }
    // The basis of this engine's llm.tps: "decode" when prompt processing is left out (Qualcomm, and Intel's dev-hooks
    // calibration mode), "" for Intel's window rate, which is what every stored Intel result is (§13.8.2).
    virtual QString llmRateBasis() const { return {}; }
    // What this engine asked the NPU for before the first measured window (Phase 4d §15): "qualcomm:v81-genie-vote",
    // "intel:<knob>"; "" = nothing beyond the runtime's defaults. Read after init(), stored on the result as npu.perf_request.
    virtual QString perfRequest() const { return {}; }
};

// Build the engine for the detected vendor's runtime. Returns null if there is
// no runnable runtime (the caller reports the N/A reason). `nullEngine()` is the
// CI/dev fake that returns deterministic numbers without any vendor runtime.
std::unique_ptr<INpuEngine> makeEngine(EngineVendor vendor, const QString &runtimePath, QString *error);
std::unique_ptr<INpuEngine> nullEngine();

} // namespace sb::npu
