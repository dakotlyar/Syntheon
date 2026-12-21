// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU test (Phase 4c design): the ITest surface (§11) and the run loop
// (§5, §7 — the NpuRun class, a RamRun/StorageRun-style steady_clock loop with
// progress monotonicity and Stop polling, no WorkerPool and no core pinning).
// Detection/vendor/runtime §3; the model pack + downloader §6; the workloads §2.
#include "tests/npu/npu_test.h"

#include "core/units.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/engine.h"
#include "tests/npu/formula_v1.h"
#include "tests/npu/formula_v2.h"
#include "tests/npu/ids.h"
#include "tests/npu/models/pack_fetcher.h"
#include "tests/npu/runtime/runtime_installer.h"
#include "tests/npu/workloads/workloads.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>

namespace sb::tests {

namespace {

// §2.2 run budget: 3 workloads × 3 windows × 5 s of measurement = 45 s, plus a
// one-time engine load + model compile/load + a short warm-up. The per-vendor
// constants are conservative upper bounds (QNN graph prepare is the 60 s worst
// case). estimate() has no detected vendor (there's no device picker, §3.4),
// so it reports this single bound.
constexpr int kMeasureSeconds = 3 * 3 * 5;   // 45 s
constexpr int kEngineLoadSeconds = 60;       // QNN graph prepare (§2.2 worst case)
constexpr int kModelLoadSeconds = 20;        // AMD/Vitis compile or QNN context
constexpr int kWarmupSeconds = 5;

// AMD has no object-detection model that gives right answers on its NPU yet (Phase 4e, spikes on both OSes), so its test runs
// classify and the LLM and shows detect as N/A. The NPU total is then over those two (the project owner's decision, constitution article 4; formula_v2.h),
// and the result says it is based on 2 of 3 tests.
const QString &kAmdNoDetect = sb::npu::kAmdNoDetectReason;
// LLM: Llama 3.2 1B is AMD's NPU build; the anchor machine's reference is TinyLlama 1.1B (Phase 4e §4).
const QString kAmdLlmNote = QStringLiteral("LLM: Llama 3.2 1B. AMD has no NPU build of the reference model (TinyLlama 1.1B), so this part isn't like for like.");

bool isAmdDetectSkipped(sb::npu::NpuVendor vendor, sb::npu::Workload w)
{
    return vendor == sb::npu::NpuVendor::Amd && w == sb::npu::Workload::Detect;
}

// The platform name for §3.3's "%1 isn't supported on %2".
QString platformText()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("Windows");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("macOS");
#elif defined(Q_OS_LINUX)
    return QStringLiteral("Linux");
#else
    return QStringLiteral("this platform");
#endif
}

// Renders a detect() reason for availability / run short-circuits, with the
// right %1/%2/%3 args (§3.3).
QString naText(const sb::npu::NpuDetect &det)
{
    using namespace sb::npu;
    QString s;
    switch (det.reason) {
    case NaReason::NoNpu:
        s = reasonString(NaReason::NoNpu);
        break;
    case NaReason::UnsupportedVendor:
        s = reasonString(NaReason::UnsupportedVendor, {vendorName(det.vendor), platformText()});
        break;
    case NaReason::RuntimeUnsafeFolder:
        s = reasonString(det.reason, {vendorName(det.vendor), platformText(), det.problemPath});
        break;
    case NaReason::DriverTooOld:
        s = reasonString(det.reason, {vendorName(det.vendor), amdMinimumDriverAmdForm(), amdMinimumDriverWindowsForm()});
        break;
    case NaReason::MemlockTooLow:
    case NaReason::SystemLibraryMissing:
        s = reasonString(det.reason, {vendorName(det.vendor), platformText(), det.problemPath});   // %3: how much it may lock, or what isn't there
        break;
    default:
        s = reasonString(det.reason, {vendorName(det.vendor)});
        break;
    }
    return s;
}

#if defined(SYNTHEON_DEV_HOOKS)
// Dev hook (§13, N8): SYNTHEON_NPU_FAKE_VENDOR=null drives the assembled test
// through the null engine on a box with no NPU. The null engine is
// vendor-agnostic, so its models resolve from the manifest's "intel" entries
// (the anchor vendor, always present in a well-formed pack).
bool fakeNullVendor()
{
    return qEnvironmentVariable("SYNTHEON_NPU_FAKE_VENDOR") == QLatin1StringView("null");
}
// Dev hook (Phase 4d §13.8): SYNTHEON_NPU_LLM_BASIS=decode runs the LLM workload in the decode-only calibration mode that
// measures the Intel decode anchor. A developer build's only; compiled out of every release build. Anything else (or
// nothing) is the normal path.
bool llmBasisDecode()
{
    return qEnvironmentVariable("SYNTHEON_NPU_LLM_BASIS") == QLatin1StringView("decode");
}
#else
bool fakeNullVendor() { return false; }
bool llmBasisDecode() { return false; }
#endif

double cvPercent(const std::array<double, 3> &v)
{
    if (v.size() < 2)
        return 0.0;
    const double mean = std::accumulate(v.begin(), v.end(), 0.0) / double(v.size());
    double sq = 0;
    for (double x : v)
        sq += (x - mean) * (x - mean);
    const double sd = std::sqrt(sq / double(v.size()));
    return mean > 0 ? sd / mean * 100.0 : 0.0;
}

// The headline field of a workload (its scored throughput) and its three raw
// per-window fields (§9).
sb::npu::Field headlineField(sb::npu::Workload w)
{
    return w == sb::npu::Workload::Llm ? sb::npu::Field::Tps : sb::npu::Field::Imgs;
}
std::array<sb::npu::Field, 3> windowFields(sb::npu::Workload w)
{
    if (w == sb::npu::Workload::Llm)
        return {sb::npu::Field::Tps0, sb::npu::Field::Tps1, sb::npu::Field::Tps2};
    return {sb::npu::Field::Img0, sb::npu::Field::Img1, sb::npu::Field::Img2};
}

// The first model of the given workload in the downloaded vendor's list.
const sb::npu::ManifestModel *findModel(const QVector<sb::npu::ManifestModel> &models, sb::npu::Workload w)
{
    const QString id = sb::npu::workloadId(w);
    for (const sb::npu::ManifestModel &m : models)
        if (m.workload == id)
            return &m;
    return nullptr;
}

// One NPU run (the much smaller RamRun/StorageRun analogue, §5): detect →
// download the model pack (a precondition, off the run clock) → load the
// engine → warm up → three workloads → finish. A direct steady_clock loop, no
// WorkerPool / core pinning; progress is monotonic and clamped to 0.999
// (P-PROG); Stop is polled between windows and workloads (P-STOP).
class NpuRun
{
public:
    // `selection`: the workload ids to run (`-s npu.<id>`); empty = the whole test, the window's run.
    explicit NpuRun(RunContext &ctx, QStringList selection = {}) : m_ctx(ctx), m_selection(std::move(selection)), m_budgetTotal(kRunSteps) {}

    TestResult run();

private:
    bool cancelled() const { return m_ctx.cancelled(); }
    std::function<bool()> cancelFn() const { return [this] { return cancelled(); }; }

    // Progress against a fixed step budget, never backwards (P-PROG). The
    // budget is the measured run only: engine load + warm-up + 3 workloads × 3
    // windows (the model-pack download is a precondition, off the run clock).
    static constexpr double kRunSteps = 2.0 + 3.0 * 3.0;
    void report(double at, const QString &stage)
    {
        m_lastFraction = std::clamp(std::max(m_lastFraction, at / m_budgetTotal), 0.0, 0.999);
        m_ctx.progress(m_lastFraction, stage);
    }
    void step(const QString &stage)
    {
        m_done += 1.0;
        report(m_done, stage);
    }

    void metric(const QString &key, const QString &sub, const QString &label, double value, const QString &unit,
                Direction direction = Direction::Neutral, bool headline = false)
    {
        m_result.metrics.append({key, sub, label, value, unit, direction, headline});
    }

    // Detect the primary vendor (or the dev-hook null fake), then map its
    // EngineVendor.
    sb::npu::NpuDetect resolveDetect() const;
    void finish(sb::npu::NpuDetect det, TestResult &r);

    RunContext &m_ctx;
    QStringList m_selection;

    double m_done = 0;
    double m_budgetTotal = 1;
    double m_lastFraction = 0;
    bool m_stopped = false;
    double m_worstSpread = 0;
    double m_cpuCoreSeconds = 0, m_cpuWallSeconds = 0;   // the CPU used over the measured windows
    QString m_perfRequest;
    std::map<QString, Status> m_status;
    std::map<QString, QString> m_reason;
    TestResult m_result;

    // Resolved at run time, remembered for finish().
    std::map<sb::npu::Workload, sb::npu::LoadedModel> m_loaded;
    QString m_packVersion;
    QString m_engineBackend;
    QString m_runtimeVersion;
    QString m_llmRateBasis;   // "decode" when the engine counts the LLM rate without prompt processing, "" for the window rate
    sb::npu::NpuVendor m_vendor = sb::npu::NpuVendor::Null;
};

sb::npu::NpuDetect NpuRun::resolveDetect() const
{
    if (fakeNullVendor()) {
        sb::npu::NpuDetect det;
        det.vendor = sb::npu::NpuVendor::Null;
        det.deviceName = QStringLiteral("null");
        det.reason = sb::npu::NaReason::None;   // runnable: the null engine needs no runtime
        return det;
    }
    return sb::npu::detect(m_ctx.system());
}

void NpuRun::finish(sb::npu::NpuDetect det, TestResult &r)
{
    const auto str = [&r](const QString &key, const QString &label, const QString &v) {
        r.metrics.append({key, {}, label, v, {}, Direction::Neutral, false});
    };
    str(sb::npu::kDeviceVendor, QStringLiteral("Vendor"), sb::npu::vendorName(det.vendor));
    str(sb::npu::kDeviceName, QStringLiteral("NPU"),
        det.deviceName.isEmpty() ? sb::npu::vendorName(det.vendor) + QStringLiteral(" NPU") : det.deviceName);
    str(sb::npu::kDeviceDriver, QStringLiteral("Driver"), det.driver);
    str(sb::npu::kDeviceRuntime, QStringLiteral("Runtime"), m_runtimeVersion);
    str(sb::npu::kEngineName, QStringLiteral("Inference engine"), m_engineBackend);
    const auto modelText = [&](sb::npu::Workload w) {
        const auto it = m_loaded.find(w);
        return it == m_loaded.end() ? QString() : it->second.name + QStringLiteral(" · ") + it->second.precision;
    };
    str(sb::npu::kModelClassify, QStringLiteral("Model (Classify)"), modelText(sb::npu::Workload::Classify));
    str(sb::npu::kModelDetect, QStringLiteral("Model (Detect)"), modelText(sb::npu::Workload::Detect));
    str(sb::npu::kModelLlm, QStringLiteral("Model (LLM)"), modelText(sb::npu::Workload::Llm));
    // Another OpenVINO than the tested one was used (an install of the person's own): say so, since
    // scores were set with the pinned version and may differ.
    if (const sb::npu::RuntimePin *pin = sb::npu::currentRuntimePin(det.vendor);
        pin && !det.pinnedRuntime && !m_runtimeVersion.isEmpty() && !m_runtimeVersion.contains(pin->version))
        str(sb::npu::kRuntimeNote, QStringLiteral("Runtime note"),
            QStringLiteral("%1: scores were set with %2 and may differ").arg(m_runtimeVersion, pin->version));
    str(sb::npu::kModelsPackVersion, QStringLiteral("Model pack"), m_packVersion);
    // The LLM isn't the reference model on AMD: said on the result, beside the number.
    if (det.vendor == sb::npu::NpuVendor::Amd)
        str(sb::npu::kLlmNote, QStringLiteral("LLM note"), kAmdLlmNote);
    // Only a decode-basis run says so. An Intel run doesn't write the metric at all, so what is stored for it is exactly what
    // it was before the decode anchor existed (§13.8.2).
    if (!m_llmRateBasis.isEmpty())
        str(sb::npu::kLlmRateBasis, QStringLiteral("LLM rate basis"), m_llmRateBasis);
    // What was asked of the NPU before the first window, and what the test cost in CPU (§15.6): reported, never scored.
    str(sb::npu::kPerfRequest, QStringLiteral("Top speed requested"),
        m_perfRequest.isEmpty() ? sb::npu::vendorId(det.vendor) + QStringLiteral(":none") : m_perfRequest);
    if (m_cpuWallSeconds > 0.0)
        r.metrics.append({sb::npu::kHostCpu, {}, QStringLiteral("CPU use (average)"), m_cpuCoreSeconds / m_cpuWallSeconds,
                          QStringLiteral("cores"), Direction::Neutral, false});
    r.metrics.append({sb::npu::kStabilitySpread, {}, QStringLiteral("Worst window CV"), m_worstSpread, QStringLiteral("%"),
                      Direction::Neutral, false});
    // §3.5: the power source metric + on-battery warning, as CPU/RAM do.
    const QJsonObject battery = m_ctx.system().data.value(QStringLiteral("battery")).toObject();
    const bool onBattery = battery.value(QStringLiteral("present")).toBool() && !battery.value(QStringLiteral("ac_online")).toBool();
    str(sb::npu::kPowerSource, QStringLiteral("Power source"), onBattery ? QStringLiteral("Battery") : QStringLiteral("AC"));
    if (onBattery)
        m_ctx.log(LogLevel::Warning, QStringLiteral("On battery: plug in AC power for repeatable numbers"));
}

TestResult NpuRun::run()
{
    const sb::npu::NpuDetect det = resolveDetect();
    // AMD has no working engine yet (4e): refuse before the model-pack
    // download rather than fail in init() afterwards (same rule as probe()).
    if (sb::npu::engineNotYetSupported(det.vendor)
        && (det.reason == sb::npu::NaReason::None || det.reason == sb::npu::NaReason::RuntimeMissing))
        return TestResult::notAvailable(sb::npu::engineNotYetSupportedText(det.vendor));
    if (det.reason != sb::npu::NaReason::None)
        return TestResult::notAvailable(naText(det));

    const QString vendorName = sb::npu::vendorName(det.vendor);
    const QString manifestVendor =
        det.vendor == sb::npu::NpuVendor::Null ? QStringLiteral("intel") : sb::npu::vendorId(det.vendor);

    m_ctx.log(LogLevel::Info,
              QStringLiteral("Starting NPU: %1%2").arg(det.vendor == sb::npu::NpuVendor::Null
                                                          ? QStringLiteral("null engine")
                                                          : vendorName)
                  .arg(det.runtimeVersion.isEmpty() ? QString() : QStringLiteral(" runtime ") + det.runtimeVersion));

    // §7 step 2: the model pack. The download happened before the run (Phase 4d §3.3,
    // §8.1); here the files are only checked, offline, before the measured clock. The
    // pack's manifest is the one embedded in the app and checked against its pin
    // (§2.1); a context may supply a fixture manifest (tests only).
    const QString cacheRoot = m_ctx.npuCacheRoot();
    // An empty cache root would make the fetcher's QDir("") write to the process
    // CWD (P-HOME leak), so refuse it up front.
    if (cacheRoot.trimmed().isEmpty())
        return TestResult::notAvailable(sb::npu::reasonString(sb::npu::NaReason::ModelMissing, {vendorName}));

    const sb::npu::PackPin *pin =
        sb::npu::packFor(det.vendor == sb::npu::NpuVendor::Null ? sb::npu::NpuVendor::Intel : det.vendor);
    if (!pin)
        return TestResult::notAvailable(sb::npu::reasonString(sb::npu::NaReason::ModelMissing, {vendorName}));
    QString packError;
    const QByteArray manifestOverride = m_ctx.npuManifestOverride();
    const std::optional<sb::npu::Pack> pack = manifestOverride.isEmpty()
        ? sb::npu::loadPack(*pin, &packError)
        : sb::npu::packFromBytes(pin->tag, manifestOverride, &packError);
    if (!pack) {
        m_ctx.log(LogLevel::Error, packError);
        return TestResult::notAvailable(sb::npu::reasonString(sb::npu::NaReason::ModelMissing, {vendorName}));
    }

    report(0.0, QStringLiteral("Checking the model pack"));
    sb::npu::PackFetcher fetcher(*pack, {}, cacheRoot);
    const sb::npu::PackStatus status = fetcher.check(manifestVendor, cancelFn());
    if (cancelled())
        return TestResult::withStatus(Status::Cancelled, defaultStoppedReason());
    if (!status.complete) {
        // Missing or damaged files fail closed (P-NET): model_missing, never a run against an unverified model.
        m_ctx.log(LogLevel::Error, QStringLiteral("The NPU models are not all on this PC (%1 of their files are missing or changed)")
                                       .arg(status.missingFiles));
        return TestResult::notAvailable(sb::npu::reasonString(sb::npu::NaReason::ModelMissing, {vendorName}));
    }
    const QVector<sb::npu::ManifestModel> packModels = sb::npu::forVendor(pack->manifest, manifestVendor);
    m_packVersion = pack->manifest.pack_version;

    // §7 step 3: resolve the three models, then build + load the engine.
    for (sb::npu::Workload w : sb::npu::kWorkloads) {
        const sb::npu::ManifestModel *mm = findModel(packModels, w);
        if (!mm && isAmdDetectSkipped(det.vendor, w))
            continue;   // AMD's pack has no detect model
        if (!mm)
            return TestResult::notAvailable(sb::npu::reasonString(sb::npu::NaReason::ModelMissing, {vendorName}));
        sb::npu::LoadedModel lm = sb::npu::loadedModelFor(fetcher, *mm);
        // `path` is the primary .xml/.bin for classify/detect, taken from the
        // FIRST manifest file. The fragile files.first() ORDERING is retired
        // for the OpenVINO engine (4c-5): a stateful LLM is multi-file
        // (openvino_model.xml/.bin + tokenizer/detokenizer), so the engine finds
        // its decoder by name inside `dir` — the model's cache directory — not
        // via path/first(). `dir` is set for every workload; classify/detect
        // still use `path` directly.
        m_loaded[w] = lm;
    }

    QString engineError;
    std::unique_ptr<sb::npu::INpuEngine> engine;
    if (det.vendor == sb::npu::NpuVendor::Null) {
        engine = sb::npu::nullEngine();
    } else {
        static const std::map<sb::npu::NpuVendor, sb::npu::EngineVendor> kEngineVendor = {
            {sb::npu::NpuVendor::Intel, sb::npu::EngineVendor::Intel},
            {sb::npu::NpuVendor::Amd, sb::npu::EngineVendor::Amd},
            {sb::npu::NpuVendor::Qualcomm, sb::npu::EngineVendor::Qualcomm},
        };
        // Syntheon's own copy of the runtime: every file is checked (size, then SHA-256) right before it is
        // loaded, before any timed window. One missing or changed file gives a crash with no message, or a
        // slower run that looks fine (Phase 4d §4.4).
        if (det.pinnedRuntime) {
            if (const sb::npu::RuntimePin *pin = sb::npu::currentRuntimePin(det.vendor)) {
                step(QStringLiteral("Checking the runtime"));
                const sb::npu::RuntimeCheck rc = sb::npu::checkInstalledRuntime(*pin, QString(), true, cancelFn());
                if (cancelled())
                    return TestResult::withStatus(Status::Cancelled, defaultStoppedReason());
                if (rc.state != sb::npu::RuntimeState::Ready) {
                    const bool unsafe = rc.state == sb::npu::RuntimeState::UnsafeFolder;
                    const bool noVc = rc.state == sb::npu::RuntimeState::VcMissing;
                    m_ctx.log(LogLevel::Error, unsafe ? QStringLiteral("The runtime's folder isn't safe to load from: %1").arg(rc.problem)
                              : noVc                  ? QStringLiteral("The runtime can't load: %1").arg(rc.problem)
                                                      : QStringLiteral("The runtime's files don't match the tested ones: %1").arg(rc.problem));
                    sb::npu::NpuDetect why{det.vendor, det.deviceName, det.driver, {}, {}, unsafe ? sb::npu::NaReason::RuntimeUnsafeFolder
                                                                                             : noVc ? sb::npu::NaReason::RuntimeVcMissing
                                                                                                    : sb::npu::NaReason::RuntimeDamaged};
                    why.problemPath = QDir::toNativeSeparators(rc.problemFolder);
                    return TestResult::notAvailable(naText(why));
                }
            }
        }
        engine = sb::npu::makeEngine(kEngineVendor.at(det.vendor), det.runtimePath, &engineError);
    }
    if (!engine)
        return TestResult::notAvailable(
            sb::npu::reasonString(sb::npu::NaReason::RuntimeLoadFailed, {vendorName, engineError}));

    // What the engine may need beyond `init()`'s one model (Phase 4d §5): the NPU's name and driver, all three models, and
    // the developer-build decode mode. The Intel, AMD and null engines ignore the first two.
    {
        sb::npu::EngineContext ec;
        ec.deviceName = det.deviceName;
        ec.driverVersion = sb::npu::npuDriverVersion(m_ctx.system(), det.vendor);
        ec.pciId = sb::npu::npuPciId(m_ctx.system(), det.vendor);
        for (sb::npu::Workload w : sb::npu::kWorkloads)
            if (m_loaded.count(w))
                ec.models[sb::npu::workloadId(w)] = m_loaded[w];
        ec.decodeBasis = llmBasisDecode();
        ec.cancelled = cancelFn();
        // An elevated app (Windows) reads copies of the models in the administrator-only tree, not the data folder's files (§14.3 S4);
        // Linux isn't elevated and reads them where they are.
        ec.security = sb::npu::systemSecurityHost();
        ec.stageModels = ec.security != nullptr;
        // The engine's own long steps are named on the page without changing the run's step budget (Intel's progress is as it was).
        ec.onStage = [this](const QString &text) { report(m_done, text); };
        engine->setContext(ec);
    }

    // Load the engine (a no-op for the null engine; the real engines dlopen the
    // runtime and compile the classify model here). Any failure maps to the
    // RuntimeLoadFailed taxonomy reason. The engine runs one model at a time;
    // the real-vendor engines re-load per workload in 4c-5 validation.
    step(QStringLiteral("Loading the engine"));
    if (!engine->init(m_loaded[sb::npu::Workload::Classify], &engineError)) {
        // An engine can say the NPU test can't run here at all (the Qualcomm NPU can't be opened from this session):
        // that is the N/A, in the engine's own words, not "the runtime failed to load".
        if (cancelled())   // Stop pressed while the engine was starting: not a failure of the runtime
            return TestResult::withStatus(Status::Cancelled, defaultStoppedReason());
        m_ctx.log(LogLevel::Error, QStringLiteral("The %1 NPU engine didn't start: %2").arg(vendorName, engineError));
        if (const QString na = engine->notAvailableReason(); !na.isEmpty())
            return TestResult::notAvailable(na);
        return TestResult::notAvailable(
            sb::npu::reasonString(sb::npu::NaReason::RuntimeLoadFailed, {vendorName, engineError}));
    }
    m_engineBackend = engine->backendName();
    // The runtime version comes from the engine (which dlopened the runtime),
    // not detect — detect() doesn't dlopen, so det.runtimeVersion is "" and the
    // Device/runtime row would otherwise always read "—". This first read covers
    // the vision-only case; a re-read after the workload loop (below) appends
    // the lazily-loaded GenAI marker when the LLM ran.
    m_runtimeVersion = engine->runtimeVersion();

    // Warm-up window: one discarded window so the first measured window doesn't
    // include the engine's own ramp (design §2.2).
    step(QStringLiteral("Warming up"));
    {
        sb::npu::Inference warm;
        QString err;
        if (!engine->runWindow(sb::npu::workloadId(sb::npu::Workload::Classify),
                               m_loaded[sb::npu::Workload::Classify], warm, &err, cancelFn())) {
            // The first window is the classify model's first use, where a known-answer check runs (Phase 4d §5.3). Wrong
            // answers aren't "the runtime didn't load": they are an Error, and never a score.
            if (err.startsWith(QLatin1String("The NPU gave a wrong answer"))) {
                m_ctx.log(LogLevel::Error, err);
                return TestResult::withStatus(Status::Error, err);
            }
            m_ctx.log(LogLevel::Error, QStringLiteral("The %1 NPU's first window failed: %2").arg(vendorName, err));
            return TestResult::notAvailable(
                sb::npu::reasonString(sb::npu::NaReason::RuntimeLoadFailed, {vendorName, err}));
        }
    }
    if (cancelled())
        return TestResult::withStatus(Status::Cancelled, defaultStoppedReason());

    // §7 step 4: the three workloads, in canonical order.
    for (sb::npu::Workload w : sb::npu::kWorkloads) {
        const QString id = sb::npu::workloadId(w);
        if (!subTestSelected(m_selection, id))
            continue;  // not picked: reported as NotRun below
        if (isAmdDetectSkipped(det.vendor, w)) {
            m_status[id] = Status::NotAvailable;
            m_reason[id] = kAmdNoDetect;
            m_ctx.subTestBegin(id);
            m_ctx.subTestEnd(id, Status::NotAvailable);
            continue;
        }
        m_status[id] = Status::Ok;
        m_ctx.subTestBegin(id);
        m_ctx.setPart(sb::npu::workloadLabel(w));

        const sb::npu::LoadedModel &model = m_loaded[w];
        const sb::npu::workloads::WorkloadResult wr =
            sb::npu::workloads::runWindows(id, *engine, model, cancelFn(), [this, w](int window) {
                step(QStringLiteral("%1 · window %2 of 3").arg(sb::npu::workloadLabel(w)).arg(window + 1));
            });

        if (wr.status == sb::npu::workloads::WorkloadStatus::Cancelled) {
            m_stopped = true;
            m_status[id] = Status::Cancelled;
        } else if (wr.status == sb::npu::workloads::WorkloadStatus::Error) {
            m_status[id] = Status::Error;
            m_reason[id] = wr.error;
            m_ctx.log(LogLevel::Error, wr.error);
        } else {
            const sb::npu::Field hf = headlineField(w);
            metric(sb::npu::key(w, hf), id, sb::npu::label(w, hf), wr.median, sb::npu::unit(w, hf),
                   Direction::HigherIsBetter, true);
            m_ctx.live({sb::npu::key(w, hf), sb::npu::label(w, hf), wr.median, sb::npu::unit(w, hf), {}, {}});
            {
                QVector<double> windows;
                for (int i = 0; i < 3; ++i)
                    windows.append(wr.windows[i]);
                m_ctx.rawWindows(sb::npu::key(w, hf), sb::npu::unit(w, hf), windows);
            }
            const auto wf = windowFields(w);
            for (int i = 0; i < 3; ++i)
                metric(sb::npu::key(w, wf[i]), id, sb::npu::label(w, wf[i]), wr.windows[i], sb::npu::unit(w, wf[i]),
                       Direction::Neutral);
            if (w == sb::npu::Workload::Llm && wr.ttftMs > 0)
                metric(sb::npu::key(w, sb::npu::Field::Ttft), id, sb::npu::label(w, sb::npu::Field::Ttft), wr.ttftMs,
                       sb::npu::unit(w, sb::npu::Field::Ttft), Direction::LowerIsBetter);
            m_worstSpread = std::max(m_worstSpread, cvPercent(wr.windows));
            m_cpuCoreSeconds += wr.cpuCoreSeconds;
            m_cpuWallSeconds += wr.wallSeconds;
        }
        m_ctx.subTestEnd(id, m_status[id]);
        if (m_stopped)
            break;
    }

    TestResult r = std::move(m_result);
    // Re-read the runtime version now that every workload has run: the OpenVINO
    // engine's LLM workload lazily loads the GenAI second runtime (DD-1 §5.4),
    // and the Runtime row should show it once present ("OpenVINO <desc> · GenAI"
    // — the C ABI has no GenAI version getter, so no number is appended).
    m_runtimeVersion = engine->runtimeVersion();
    m_llmRateBasis = engine->llmRateBasis();
    m_perfRequest = engine->perfRequest();
    finish(det, r);
    int picked = 0;
    for (sb::npu::Workload w : sb::npu::kWorkloads) {
        const QString id = sb::npu::workloadId(w);
        if (!subTestSelected(m_selection, id)) {
            r.subResults.append({id, Status::NotRun, QStringLiteral("not selected"), {}});
            continue;
        }
        ++picked;
        const auto it = m_status.find(id);
        if (it == m_status.end())
            continue;   // never started (Stop landed before it)
        r.subResults.append({id, it->second, m_reason[id], {}});
    }

    if (m_stopped) {
        r.status = Status::Cancelled;
    } else {
        int ok = 0;
        QString firstProblem;
        for (const SubResult &s : std::as_const(r.subResults)) {
            if (s.status == Status::NotRun)
                continue;  // not picked
            if (s.status == Status::Ok)
                ++ok;
            else if (firstProblem.isEmpty())
                firstProblem = s.reason;
        }
        if (ok == picked) {
            r.status = Status::Ok;
        } else if (m_selection.isEmpty() && det.vendor == sb::npu::NpuVendor::Amd && sb::npu::formula_v2::isAmdTwoOfThree(r.subResults)) {
            // Classify and the LLM ran and detect is simply not there for AMD: the NPU counts like any other test, on 2 of 3.
            r.status = Status::Ok;
            r.metrics.append({sb::npu::kScoreBasis, {}, QStringLiteral("NPU score basis"), sb::npu::kScoreBasisTwoOfThree, {}, Direction::Neutral, false});
        } else if (ok > 0) {
            r.status = Status::Partial;
            r.statusReason = QStringLiteral("No NPU score: not every workload ran");
        } else if (!m_selection.isEmpty() && std::all_of(r.subResults.cbegin(), r.subResults.cend(), [](const SubResult &x) {
                       return x.status == Status::NotRun || x.status == Status::NotAvailable;
                   })) {
            // Only workloads that aren't there (AMD has no detect) were asked for: that's "not available", not a failure.
            r.status = Status::NotAvailable;
            r.statusReason = firstProblem;
        } else {
            r.status = Status::Error;
            r.statusReason = firstProblem;
        }
    }
    m_ctx.progress(1.0, QStringLiteral("Done"));
    return r;
}

} // namespace

NpuTest::NpuTest()
{
    m_info.id = QStringLiteral("npu");
    m_info.name = QStringLiteral("NPU");
    m_info.summary = QStringLiteral("Dedicated NPU inference: classification, detection, small LLM");
    m_info.colorToken = QStringLiteral("t-npu");
    // testVersion 1: this is the real measurement (replaces the stub).
    // formulaVersion 1: the task-19 calibration froze the anchors to the NPU anchor machine
    // (Intel Core Ultra 7 268V / Intel AI Boost), pack_version "2" (§16.3).
    // testVersion 2 / formulaVersion 2 (Phase 4d §15): every NPU is asked for its top speed before the first window; the LLM rate
    // can be counted two ways, so there are four anchors, not set until the project owner approves them. Earlier results keep
    // testVersion 1 and formula v1 (formula_v1.cpp is untouched).
    m_info.testVersion = 2;
    m_info.formulaVersion = 2;
    // D15: every run runs all three workloads; none is selectable.
    m_info.subTests = {{QStringLiteral("classify"), QStringLiteral("Classify"), false, true, true},
                       {QStringLiteral("detect"), QStringLiteral("Detect"), false, true, true},
                       {QStringLiteral("llm"), QStringLiteral("LLM"), false, true, true}};
}

Availability NpuTest::probe(const ProbeContext &ctx) const
{
    // The developer-build fake (SYNTHEON_NPU_FAKE_VENDOR=null) is an NPU test that can be picked on a PC with no NPU, as run() already treats
    // it; without this a re-probe (after a run, or a change of options) would take the pretence away again.
    if (fakeNullVendor()) {
        Availability a = Availability::available();
        a.capabilities.append({QStringLiteral("null engine (developer build)"), Tone::Neutral});
        return a;
    }
    const sb::npu::NpuDetect det = sb::npu::detect(ctx.system());
    if (sb::npu::engineNotYetSupported(det.vendor)
        && (det.reason == sb::npu::NaReason::None || det.reason == sb::npu::NaReason::RuntimeMissing))
        return Availability::unavailable(sb::npu::engineNotYetSupportedText(det.vendor));
    switch (det.reason) {
    case sb::npu::NaReason::None: {
        Availability a = Availability::available();
        a.capabilities.append({sb::npu::vendorName(det.vendor) + QStringLiteral(" NPU"), Tone::Good});
        a.capabilities.append({det.runtimeVersion.isEmpty() ? QStringLiteral("runtime installed")
                                                            : QStringLiteral("runtime %1").arg(det.runtimeVersion),
                               Tone::Neutral});
        a.capabilities.append({QStringLiteral("model pack downloads on first run"), Tone::Neutral});
        return a;
    }
    case sb::npu::NaReason::RuntimeVcMissing:
    case sb::npu::NaReason::RuntimeDamaged:   // Syntheon's own copy changed: a fixable install, like a missing one
    case sb::npu::NaReason::RuntimeMissing:
        // A missing runtime is a fixable user install — available, but a guided-setup Precondition (preconditions()) blocks the
        // run (D4). AMD's is Syntheon's own pinned copy now (Phase 4e), the same as Intel's and Qualcomm's.
        return Availability::available();
    default:
        return Availability::unavailable(naText(det));
    }
}

OptionSchema NpuTest::options(const ProbeContext &ctx, const Availability &) const
{
    // §3.4: no device picker — Info rows only.
    const sb::npu::NpuDetect det = sb::npu::detect(ctx.system());
    OptionSchema o;
    const auto info = [&](const char *key, const char *label, const QString &value, Tone tone = Tone::Neutral) {
        OptionDef d;
        d.key = QLatin1StringView(key);
        d.label = QLatin1StringView(label);
        d.kind = OptionKind::Info;
        d.infoValue = value;
        d.infoTone = tone;
        o.options.append(d);
    };

    info("device", "NPU",
         det.vendor == sb::npu::NpuVendor::Null
             ? QStringLiteral("None")
             : det.deviceName.isEmpty() ? sb::npu::vendorName(det.vendor) + QStringLiteral(" NPU") : det.deviceName);

    QString runtime;
    if (det.reason == sb::npu::NaReason::None)
        runtime = det.runtimeVersion.isEmpty() ? QStringLiteral("installed") : det.runtimeVersion;
    else if (det.reason == sb::npu::NaReason::RuntimeMissing)
        runtime = QStringLiteral("missing — guided setup");
    else if (det.reason == sb::npu::NaReason::RuntimeDamaged)
        runtime = QStringLiteral("damaged — reinstall it");
    else if (det.reason == sb::npu::NaReason::RuntimeVcMissing)
        runtime = QStringLiteral("needs Microsoft's Visual C++ runtime");
    else
        runtime = naText(det);
    info("runtime", "Runtime", runtime);

    info("models", "Model pack", QStringLiteral("downloads on first run"));

    info("workload.classify", "Classify", QStringLiteral("image classification · images/s"));
    info("workload.detect", "Detect", QStringLiteral("object detection · images/s"));
    info("workload.llm", "LLM", QStringLiteral("small LLM text generation · tokens/s"));
    return o;
}

QList<Precondition> NpuTest::preconditions(const OptionValues &, const ProbeContext &ctx) const
{
    // A no-NPU / unsupported machine is Unavailable: the
    // test reports N/A and can't run, so there's nothing to block pre-start (a
    // Model-pack precondition would be a red herring on a machine that can't run
    // the test at all, and would fail a no-NPU snapshot's pre-start check).
    if (probe(ctx).state == Availability::State::Unavailable)
        return {};

    QList<Precondition> out;
    const sb::npu::NpuDetect det = sb::npu::detect(ctx.system());
    const QString vendor = sb::npu::vendorName(det.vendor);

    // Guided setup (runtime missing) — blocks the run until the runtime is installed (D4). The
    // descriptive text + URL live in `label` (the fill-width text); `detail` is
    // a short status badge so the Pill doesn't overflow.
    if (det.reason == sb::npu::NaReason::RuntimeVcMissing) {
        Precondition p;
        p.id = QStringLiteral("runtime");
        p.label = QStringLiteral("The %1 NPU runtime needs Microsoft's Visual C++ runtime, which isn't installed.").arg(vendor);
        p.state = Precondition::State::NotMet;
        p.detail = QStringLiteral("Needs one more part");
        out.append(p);
    }
    if (det.reason == sb::npu::NaReason::RuntimeDamaged) {
        Precondition p;
        p.id = QStringLiteral("runtime");
        p.label = QStringLiteral("Some of the %1 NPU runtime's files are missing or changed. Reinstall it.").arg(vendor);
        p.state = Precondition::State::NotMet;
        p.detail = QStringLiteral("Damaged");
        out.append(p);
    }
    if (det.reason == sb::npu::NaReason::RuntimeMissing) {
        Precondition p;
        p.id = QStringLiteral("runtime");
        // The install button sits beside this row (Phase 4d §8.2); the words only say what is missing.
        p.label = QStringLiteral("%1's runtime isn't installed.").arg(vendor);
        p.state = Precondition::State::NotMet;
        p.detail = QStringLiteral("Not installed");
        out.append(p);
    }

    // Model pack: there is always a source (GitHub unless Settings overrides it),
    // so the pack is never "not set"; it downloads on first run.
    Precondition models;
    models.id = QStringLiteral("models");
    models.state = Precondition::State::Met;
    models.label = QStringLiteral("Model pack");
    models.detail = QStringLiteral("Downloads on first run");
    out.append(models);
    return out;
}

Validation NpuTest::validate(const OptionValues &) const
{
    // §11: nothing to validate beyond the generic checks (there's no free-form
    // input; the pack URL is a Settings value).
    return Validation::success();
}

std::chrono::seconds NpuTest::estimate(const OptionValues &) const
{
    return std::chrono::seconds(kMeasureSeconds + kEngineLoadSeconds + kModelLoadSeconds + kWarmupSeconds);
}

std::chrono::seconds NpuTest::timeLimit(const OptionValues &o) const
{
    // 2 × the estimate + 60 s (§2.2), plain wall-clock (no stub time scale —
    // NPU inference is real wall-clock, P-HOOK).
    return std::chrono::seconds(2 * estimate(o).count() + 60);
}

TestResult NpuTest::run(RunContext &ctx, const OptionValues &options)
{
    NpuRun run(ctx, selectedSubTests(options));
    return run.run();
}

ScoreBreakdown NpuTest::score(const TestResult &result) const
{
    // The result's own test version picks the formula: version 1 results (every NPU result stored before 4d) keep formula v1.
    return result.testVersion >= 2 ? sb::npu::formula_v2::score(result) : sb::npu::formula_v1::score(result);
}

sb::npu::NpuVendor npuPackVendor(const SystemSnapshot &snapshot)
{
    const sb::npu::NpuVendor v = fakeNullVendor() ? sb::npu::NpuVendor::Intel : sb::npu::detect(snapshot).vendor;
    return sb::npu::packFor(v) ? v : sb::npu::NpuVendor::Null;
}

} // namespace sb::tests
