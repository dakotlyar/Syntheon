// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/controllers/npu_setup_controller.h"

#include "app/controllers/run_controller.h"
#include "app/controllers/storage_controller.h"
#include "storage/settings_store.h"
#include "storage/storage.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/engine.h"
#include "tests/npu/models/pack_fetcher.h"
#include "tests/npu/models/packs.h"
#include "tests/npu/npu_test.h"
#include "tests/npu/runtime/runtime_pins.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QMetaObject>
#include <QThread>
#include <QVariantMap>

#include <algorithm>
#include <cmath>

namespace sb {

namespace {

using namespace sb::npu;

QString mbText(qint64 bytes)
{
    return QStringLiteral("%1 MB").arg(std::max<qint64>(1, (bytes + 500000) / 1000000));
}

// "Intel OpenVINO 2026.4.1": what the Settings row names. An id the table doesn't know shows as it is.
QString productName(const RuntimePin &pin)
{
    if (pin.id == QLatin1String("openvino-genai"))
        return QStringLiteral("OpenVINO");
    if (pin.id == QLatin1String("ryzenai"))
        return QStringLiteral("Ryzen AI");
    if (pin.id.contains(QLatin1String("onnx")) || pin.id.contains(QLatin1String("qnn")))
        return QStringLiteral("ONNX Runtime");
    return pin.id;
}

// A download step's label from the archive's file name. Names the table doesn't know show as they are.
QString downloadLabel(const RuntimePin &pin, const RuntimeArchive &a, int count)
{
    const QString n = a.name.toLower();
    if (count == 1)
        return QStringLiteral("Download %1's runtime").arg(vendorName(pin.vendor));
    if (n.contains(QLatin1String("geniex")))
        return QStringLiteral("Download GenieX");
    if (n.contains(QLatin1String("qnn")))
        return QStringLiteral("Download ONNX Runtime's Qualcomm provider");
    if (n.contains(QLatin1String("onnxruntime")))
        return QStringLiteral("Download ONNX Runtime");
    return QStringLiteral("Download %1").arg(a.name);
}

const QString kVcLink = QStringLiteral("https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist");
const QString kDriverLink = QStringLiteral("https://github.com/intel/linux-npu-driver/releases");
const QString kIntelRuntimeLink = QStringLiteral("https://github.com/openvinotoolkit/openvino_genai/releases");

Pack embeddedPack(NpuVendor vendor, bool *ok)
{
    *ok = false;
    if (const PackPin *p = packFor(vendor)) {
        if (auto pack = loadPack(*p, nullptr)) {
            *ok = true;
            return *pack;
        }
    }
    return {};
}

// The real "does the NPU answer" check: the runtime loads and compiles the classify model. Without the
// models there is nothing to compile, so the check is only that detection finds the runtime in order.
// What a folder holds, without following links (the real size on disk, not the pin's).
qint64 folderBytes(const QString &folder)
{
    qint64 n = 0;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::System | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        n += it.fileInfo().size();
    }
    return n;
}

QString realCheck(NpuVendor vendor, const NpuDetect &det, const SystemSnapshot &snapshot, const CancelFn &cancelled, const Pack &pack,
                  const QString &cacheRoot, const RuntimePin &pin, const QString &runtimesParent)
{
    if (det.reason != NaReason::None)
        return reasonString(det.reason, {vendorName(vendor), QString(), det.problemPath});
    // Syntheon's own copy: every file's size and SHA-256 are checked right before it is loaded (§4.4), here as in a test.
    if (det.pinnedRuntime) {
        const RuntimeCheck rc = checkInstalledRuntime(pin, runtimesParent, true, cancelled);
        if (cancelled && cancelled())
            return QStringLiteral("Cancelled");
        if (rc.state == RuntimeState::UnsafeFolder)   // the same words detection uses, with the folder named
            return reasonString(NaReason::RuntimeUnsafeFolder, {vendorName(vendor), QString(), QDir::toNativeSeparators(rc.problemFolder)});
        if (rc.state == RuntimeState::VcMissing)
            return reasonString(NaReason::RuntimeVcMissing, {vendorName(vendor)});
        if (rc.state != RuntimeState::Ready)
            return QStringLiteral("The runtime's files don't match the tested ones: %1").arg(rc.problem);
    }
    if (vendor == NpuVendor::Null)
        return {};
    const EngineVendor ev = vendor == NpuVendor::Intel ? EngineVendor::Intel : vendor == NpuVendor::Amd ? EngineVendor::Amd : EngineVendor::Qualcomm;
    return npuSetupModelCheck(vendor, det, snapshot, cancelled, pack, cacheRoot, [&](QString *error) { return makeEngine(ev, det.runtimePath, error); });
}

} // namespace

QString npuSetupModelCheck(npu::NpuVendor vendor, const npu::NpuDetect &det, const SystemSnapshot &snapshot, const std::function<bool()> &cancelled,
                           const npu::Pack &pack, const QString &cacheRoot,
                           const std::function<std::unique_ptr<npu::INpuEngine>(QString *)> &makeTheEngine, const QString &machineRoot, bool forceStaging)
{
    using namespace npu;
    const PackFetcher fetcher(pack, {}, cacheRoot);
    const QString v = vendorId(vendor);
    // Every file's SHA-256 is checked, not only its size, before an elevated engine compiles it (Phase 4d §14.3 S2): a file of the right
    // size with other contents must not get as far as a compiler.
    const PackStatus status = fetcher.check(v, cancelled);
    if (cancelled && cancelled())
        return QStringLiteral("Cancelled");
    if (!status.complete)
        return {};   // no models yet (or a damaged file): the first test says so; the check here is only that the runtime loads
    const QVector<ManifestModel> models = forVendor(pack.manifest, v);
    const ManifestModel *classify = nullptr;
    for (const ManifestModel &m : models)
        if (m.workload == QLatin1String("classify"))
            classify = &m;
    if (!classify || classify->files.isEmpty())
        return {};
    const LoadedModel lm = loadedModelFor(fetcher, *classify);
    QString error;
    std::unique_ptr<INpuEngine> engine = makeTheEngine(&error);
    if (cancelled && cancelled())
        return QStringLiteral("Cancelled");
    if (!engine)
        return error;
    // The Qualcomm engine opens the LLM as well as the image models, and names its compile cache from the chip and driver: it needs
    // the same context a test run gives it (without it init() could never succeed). AMD's does the same with the classify model alone
    // here: its init compiles that model once (the "Preparing the NPU" step) and checks the placement and the known answer.
    // Intel's engine reads copies of the models in the administrator-only tree too (§14.3 S4); the check starts it on the classify model
    // alone (the LLM's pipeline takes about 40 s to create, and a copy of it isn't needed to see that the runtime answers).
    {
        EngineContext ec;
        ec.deviceName = det.deviceName;
        ec.driverVersion = npuDriverVersion(snapshot, vendor);
        ec.pciId = npuPciId(snapshot, vendor);
        ec.cancelled = cancelled;
        ec.security = systemSecurityHost();
        ec.stageModels = ec.security != nullptr || forceStaging;
        ec.machineRoot = machineRoot;
        for (const ManifestModel &m : models)
            if (const auto w = workloadFromId(QStringView{m.workload}))
                if (vendor == NpuVendor::Qualcomm || *w == Workload::Classify)   // AMD and Intel: the classify model alone
                    ec.models[workloadId(*w)] = loadedModelFor(fetcher, m);
        engine->setContext(ec);
    }
    if (!engine->init(lm, &error)) {
        if (cancelled && cancelled())
            return QStringLiteral("Cancelled");
        return error;
    }
    return {};
}

NpuSetupController::NpuSetupController(SettingsStore &settings, Storage &storage, StorageController &storageController, RunController &run,
                                       std::function<SystemSnapshot()> snapshot, QObject *parent)
    : QObject(parent), m_settings(settings), m_storage(storage), m_storageController(storageController), m_run(run), m_snapshot(std::move(snapshot))
{
    m_backend.install = [](const RuntimePin &pin, bool vcOnly, const CancelFn &cancelled,
                           const std::function<void(const InstallProgress &)> &progress) {
        const std::unique_ptr<Archiver> archiver = makeSystemArchiver();
        const std::unique_ptr<VcHost> vc = makeSystemVcHost();
        InstallOptions o;
        o.archiver = archiver.get();
        o.vcHost = vc.get();
        RuntimeInstaller installer(pin, o);
        return vcOnly ? installer.installVcRuntime(cancelled, progress) : installer.install(cancelled, progress);
    };
    m_backend.vcMissing = [](const QString &arch) {
        const std::unique_ptr<VcHost> vc = makeSystemVcHost();
        return vc && !vc->present(arch) && vcRedistPinFor(arch) != nullptr;
    };
    m_backend.models = [](const Pack &pack, const QString &source, const QString &cacheRoot, const QString &vendor, const CancelFn &cancelled,
                          const std::function<void(const FetchProgress &)> &progress) {
        PackFetcher fetcher(pack, source, cacheRoot);
        return fetcher.fetch(vendor, cancelled, progress);
    };
    m_backend.pinFor = [](NpuVendor v) { return currentRuntimePin(v); };
    m_backend.detect = [this] { return npu::detect(m_snapshot ? m_snapshot() : SystemSnapshot{}); };
    // The check needs the detection, the pack and the data folder, all read on the GUI thread before the worker starts.
    m_backend.check = nullptr;
    // A run, a model download or a check of the model files locks the runtime row too.
    connect(&m_run.npuPack(), &NpuPackController::lockedChanged, this, &NpuSetupController::lockedChanged);
}

NpuSetupController::~NpuSetupController()
{
    if (m_cancel)
        m_cancel->store(true);
    joinWorker();
    unlockEverything();
}

void NpuSetupController::setBackendForTest(Backend backend)
{
    // A field left empty keeps the real one.
    if (backend.install)
        m_backend.install = std::move(backend.install);
    if (backend.vcMissing)
        m_backend.vcMissing = std::move(backend.vcMissing);
    if (backend.models)
        m_backend.models = std::move(backend.models);
    if (backend.check)
        m_backend.check = std::move(backend.check);
    if (backend.pinFor)
        m_backend.pinFor = std::move(backend.pinFor);
    if (backend.detect)
        m_backend.detect = std::move(backend.detect);
    m_backend.root = backend.root;
    refresh();
}

void NpuSetupController::joinWorker()
{
    if (!m_thread)
        return;
    m_thread->wait();
    delete m_thread;
    m_thread = nullptr;
}

void NpuSetupController::waitForIdle()
{
    joinWorker();
}

const RuntimePin *NpuSetupController::pin() const
{
    return m_vendor == NpuVendor::Null || !m_backend.pinFor ? nullptr : m_backend.pinFor(m_vendor);
}

// --------------------------------------------------------------------------- what is installed

void NpuSetupController::applyDetect(const NpuDetect &d)
{
    m_vendor = d.vendor;
    m_deviceName = d.deviceName;
    m_foundVersion = d.runtimeVersion;
    m_problemPath = d.problemPath;
    QString state = QStringLiteral("none");
    const RuntimePin *p = pin();
    if (d.vendor != NpuVendor::Null && p) {
        switch (d.reason) {
        case NaReason::None:
            state = d.pinnedRuntime ? QStringLiteral("ready") : QStringLiteral("other");
            break;
        case NaReason::RuntimeMissing:
            state = QStringLiteral("missing");
            break;
        case NaReason::RuntimeDamaged:
            state = QStringLiteral("damaged");
            break;
        case NaReason::RuntimeUnsafeFolder:
            state = QStringLiteral("unsafe");
            break;
        case NaReason::RuntimeVcMissing:
            state = QStringLiteral("vcmissing");
            break;
        case NaReason::DriverMissing:
            // The Linux notice and commands are for Linux: on Windows the driver comes from Windows Update or the PC maker.
            state = p->os == QLatin1String("linux") ? QStringLiteral("driver") : QStringLiteral("windriver");
            break;
        case NaReason::NoDeviceAccess:
            state = QStringLiteral("access");
            break;
        case NaReason::MemlockTooLow:
            state = QStringLiteral("memlock");   // AMD on Linux: m_problemPath holds how much this account may lock now
            break;
        case NaReason::SystemLibraryMissing:
            state = QStringLiteral("syslib");    // AMD on Linux: m_problemPath names the library (or the glibc) that isn't there
            break;
        default:
            break;   // no NPU, an unsupported one, a load failure: nothing this can set up
        }
    }
    setState(state);
}

void NpuSetupController::setState(const QString &state)
{
    if (m_state != state) {
        m_state = state;
        emit noticeChanged();
    }
    emit stateChanged();
}

void NpuSetupController::refresh()
{
    if (m_scenario || running())
        return;
    if (m_backend.detect)
        applyDetect(m_backend.detect());
    // What the installed folder really holds (it changes when the pin's file list is trimmed).
    m_installedBytes = 0;
    if (m_state == QLatin1String("ready"))
        if (const RuntimePin *p = pin())
            m_installedBytes = folderBytes(installFolder(*p, m_backend.root));
    // What the models would add: only what is still missing from the data folder, by size.
    m_modelsMissingBytes = 0;
    if (m_vendor != NpuVendor::Null) {
        bool ok = false;
        const Pack pack = embeddedPack(m_vendor, &ok);
        if (ok) {
            const PackFetcher f(pack, {}, m_storage.dataDir());
            m_modelsMissingBytes = f.quickCheck(vendorId(m_vendor)).missingBytes;
        }
    }
    emit noticeChanged();
    emit includeModelsChanged();
}

bool NpuSetupController::available() const
{
    return m_state != QLatin1String("none");
}

QString NpuSetupController::vendorName() const
{
    return npu::vendorName(m_vendor);
}

bool NpuSetupController::needsSetup() const
{
    return m_state == QLatin1String("missing") || m_state == QLatin1String("damaged") || m_state == QLatin1String("vcmissing");
}

QString NpuSetupController::installLabel() const
{
    if (m_state == QLatin1String("damaged") || m_state == QLatin1String("ready"))
        return QStringLiteral("Reinstall");
    return m_state == QLatin1String("vcmissing") ? QStringLiteral("Install") : QStringLiteral("Download and install");
}

// --------------------------------------------------------------------------- the words

QString NpuSetupController::runtimeSizeText() const
{
    const RuntimePin *p = pin();
    if (p && m_state == QLatin1String("vcmissing")) {   // only that one step is left
        const VcRedistPin *vc = vcRedistPinFor(p->arch);
        return vc ? mbText(vc->size) : QString();
    }
    return p ? mbText(p->downloadBytes()) : QString();
}

QString NpuSetupController::modelsSizeText() const
{
    return mbText(m_modelsMissingBytes);
}

QString NpuSetupController::totalSizeText() const
{
    const RuntimePin *p = pin();
    qint64 runtime = p ? p->downloadBytes() : 0;
    if (p && m_state == QLatin1String("vcmissing")) {   // only the Visual C++ step is left
        const VcRedistPin *vc = vcRedistPinFor(p->arch);
        runtime = vc ? vc->size : 0;
    }
    return mbText(runtime + (m_includeModels ? m_modelsMissingBytes : 0));
}

void NpuSetupController::setIncludeModels(bool on)
{
    if (m_includeModels == on)
        return;
    m_includeModels = on;
    emit includeModelsChanged();
    emit noticeChanged();
}

bool NpuSetupController::noticeShown() const
{
    if (running() && !m_dialogOpen)
        return true;   // in the background: the Notice carries the progress
    if (m_phase != QLatin1String("idle"))
        return false;
    if (m_notNow)
        return false;
    return needsSetup() || m_state == QLatin1String("driver") || m_state == QLatin1String("access") || m_state == QLatin1String("windriver")
           || m_state == QLatin1String("memlock") || m_state == QLatin1String("syslib");
}

QString NpuSetupController::noticeTitle() const
{
    if (running())
        return QStringLiteral("Setting up your NPU");
    if (m_state == QLatin1String("driver") || m_state == QLatin1String("windriver"))
        return QStringLiteral("Your NPU needs a driver");
    if (m_state == QLatin1String("vcmissing"))
        return QStringLiteral("One more part to install");
    if (m_state == QLatin1String("access"))
        return QStringLiteral("Your account can't use the NPU yet");
    if (m_state == QLatin1String("memlock"))
        return QStringLiteral("Your account can't lock enough memory for the NPU yet");
    if (m_state == QLatin1String("syslib"))
        return QStringLiteral("The NPU test needs a system library");
    return QStringLiteral("Set up your NPU to test it");
}

QString NpuSetupController::noticeText() const
{
    if (running()) {
        // In steps of 5%, so a screen reader isn't told every second.
        const int pct = int(std::round(fraction() * 20.0)) * 5;
        return QStringLiteral("About %1% done. Show it to see the steps.").arg(pct);
    }
    if (m_state == QLatin1String("driver"))
        return QStringLiteral("%1's NPU driver for Linux isn't installed.").arg(vendorName());
    if (m_state == QLatin1String("windriver"))
        return QStringLiteral("The NPU's driver isn't installed. Get it through Windows Update or from your PC maker.");
    if (m_state == QLatin1String("vcmissing"))
        return QStringLiteral("%1's runtime is installed, but Microsoft's Visual C++ runtime isn't.").arg(vendorName());
    if (m_state == QLatin1String("access"))
        return QStringLiteral("Add your account to the render group, then restart the PC.");
    if (m_state == QLatin1String("memlock"))
        return QStringLiteral("This account may only lock %1 of memory, and the NPU test needs 1 GB. Allow more, then restart the PC.").arg(m_problemPath);
    if (m_state == QLatin1String("syslib"))
        return QStringLiteral("%1 isn't on this PC.").arg(m_problemPath);
    if (m_state == QLatin1String("damaged"))
        return QStringLiteral("Some of %1's runtime files are missing or changed. %2.").arg(vendorName(), totalSizeText() + QStringLiteral(" to reinstall"));
    const QString lic = licenseText();
    return QStringLiteral("%1's runtime isn't installed. %2%3.%4")
        .arg(vendorName(), totalSizeText(), m_includeModels && modelsNeeded() ? QStringLiteral(", including the test models") : QString(),
             lic.isEmpty() ? QString() : QLatin1Char(' ') + lic);
}

QString NpuSetupController::noticePrimary() const
{
    if (running())
        return QStringLiteral("Show");
    if (m_state == QLatin1String("windriver"))
        return {};   // nothing to press: the driver isn't Syntheon's to install
    if (m_state == QLatin1String("driver") || m_state == QLatin1String("access") || m_state == QLatin1String("memlock") || m_state == QLatin1String("syslib"))
        return QStringLiteral("Show how");
    return installLabel();
}

QString NpuSetupController::noticeSecondary() const
{
    return running() ? QString() : QStringLiteral("Not now");
}

QString NpuSetupController::dialogTitle() const
{
    if (m_phase == QLatin1String("failed"))
        return QStringLiteral("Setup stopped");
    if (m_phase == QLatin1String("done"))
        return QStringLiteral("Your NPU is ready");
    return QStringLiteral("Setting up your NPU");
}

QString NpuSetupController::dialogSubtitle() const
{
    if (m_phase == QLatin1String("failed")) {
        if (m_failedStage == QLatin1String("vc") || m_failedStage == QLatin1String("check") || m_failedStage == QLatin1String("models"))
            return QStringLiteral("%1 NPU · the runtime is installed").arg(vendorName());
        return QStringLiteral("%1 NPU · nothing was changed outside Syntheon's folder").arg(vendorName());
    }
    if (m_phase == QLatin1String("done"))
        return m_rebootNeeded ? QStringLiteral("Windows wants a restart to finish Microsoft's Visual C++ runtime.")
                              : QStringLiteral("Installed %1. You can run the NPU test now.").arg(whereText());
    return m_cancelling ? QStringLiteral("Stopping…") : QStringLiteral("You can keep using Syntheon while this runs.");
}

QVariantList NpuSetupController::steps() const
{
    QVariantList out;
    for (const Step &s : m_steps)
        out.append(QVariantMap{{QStringLiteral("id"), s.id},
                               {QStringLiteral("label"), s.label},
                               {QStringLiteral("value"), s.value},
                               {QStringLiteral("state"), s.state}});
    return out;
}

double NpuSetupController::fraction() const
{
    const qint64 total = m_runtimeBytes + m_modelsBytes;
    if (total <= 0)
        return 0;
    return std::clamp(double(m_runtimeDone + m_modelsDoneBytes) / double(total), 0.0, 1.0);
}

QString NpuSetupController::progressText() const
{
    const qint64 total = m_runtimeBytes + m_modelsBytes;
    const qint64 done = m_runtimeDone + m_modelsDoneBytes;
    return QStringLiteral("%1 of %2").arg(done / 1000000).arg(mbText(total));
}

QStringList NpuSetupController::driverCommands() const
{
    // Intel's packages (linux-npu-driver release page): the Level Zero loader from the distribution, then the three
    // .deb files saved from the release page. For Ubuntu and Debian; other distributions follow Intel's page.
    return {QStringLiteral("sudo apt install libze1"),
            QStringLiteral("sudo dpkg -i intel-fw-npu_*.deb intel-level-zero-npu_*.deb intel-driver-compiler-npu_*.deb")};
}

QString NpuSetupController::driverUrl() const
{
    return kDriverLink;
}

QString NpuSetupController::accessCommand() const
{
    return QStringLiteral("sudo usermod -aG render $USER");
}

QString NpuSetupController::memlockCommand() const
{
    // The shell fills in $USER; the file takes effect at the next sign-in.
    return npu::memlockCommand(QStringLiteral("$USER"));
}

QString NpuSetupController::syslibCommand() const
{
    return QStringLiteral("sudo apt install libncurses6");
}

QString NpuSetupController::hostDetail() const
{
    return m_problemPath;
}

QString NpuSetupController::runtimeName() const
{
    const RuntimePin *p = pin();
    return p ? QStringLiteral("%1 %2 %3").arg(vendorName(), productName(*p), p->version) : QString();
}

QString NpuSetupController::runtimeStateText() const
{
    if (running())
        return QStringLiteral("Installing…");
    if (m_state == QLatin1String("ready"))
        return QStringLiteral("Ready");
    if (m_state == QLatin1String("other"))
        return QStringLiteral("Installed elsewhere");
    if (m_state == QLatin1String("damaged"))
        return QStringLiteral("Damaged");
    if (m_state == QLatin1String("unsafe"))
        return QStringLiteral("Folder not safe");
    if (m_state == QLatin1String("driver") || m_state == QLatin1String("windriver"))
        return QStringLiteral("Driver needed");
    if (m_state == QLatin1String("vcmissing"))
        return QStringLiteral("Needs one more part");
    if (m_state == QLatin1String("access"))
        return QStringLiteral("No device access");
    if (m_state == QLatin1String("memlock"))
        return QStringLiteral("Needs more locked memory");
    if (m_state == QLatin1String("syslib"))
        return QStringLiteral("Needs a system library");
    return QStringLiteral("Not installed");
}

QString NpuSetupController::runtimeProblem() const
{
    if (m_state != QLatin1String("unsafe"))
        return {};
    // The detection's own words (a sentence that starts in lower case, as every reason does), made a sentence.
    QString s = reasonString(NaReason::RuntimeUnsafeFolder, {vendorName(), QString(), m_problemPath});
    if (!s.isEmpty())
        s[0] = s.at(0).toUpper();
    return s;
}

QString NpuSetupController::runtimeInfo() const
{
    const RuntimePin *p = pin();
    if (!p || m_state == QLatin1String("unsafe"))
        return {};
    if (running())
        return progressText();
    if (m_state == QLatin1String("ready"))
        return QStringLiteral("%1 · installed %2").arg(mbText(m_installedBytes > 0 ? m_installedBytes : p->installedBytes()), whereText());
    if (m_state == QLatin1String("other"))
        return m_foundVersion.isEmpty() ? QStringLiteral("Found on this PC; scores were set with %1").arg(p->version)
                                        : QStringLiteral("Version %1 found on this PC; scores were set with %2").arg(m_foundVersion, p->version);
    return QStringLiteral("%1 to download").arg(runtimeSizeText());
}

// AMD's runtime comes under AMD's own license; the line goes before the install button (Phase 4e §2). No checkbox, no stored setting.
QString NpuSetupController::licenseText() const
{
    return vendor() == NpuVendor::Amd ? QStringLiteral("AMD's Ryzen AI runtime is under AMD's license. Installing it means you accept it.") : QString();
}

QString NpuSetupController::licenseUrl() const
{
    return vendor() == NpuVendor::Amd ? QStringLiteral("https://ryzenai.docs.amd.com/en/latest/licenses.html") : QString();
}

QString NpuSetupController::whereText() const
{
    const RuntimePin *p = pin();
    return p && p->os == QLatin1String("windows") ? QStringLiteral("for everyone on this PC") : QStringLiteral("in your own Syntheon folder");
}

bool NpuSetupController::locked() const
{
    return running() || m_run.running() || m_run.npuPack().locked();
}

QString NpuSetupController::lockedReason() const
{
    if (running())
        return QStringLiteral("The NPU is being set up");
    if (m_run.running())
        return QStringLiteral("A test is running");
    if (m_run.npuPack().locked())
        return m_run.npuPack().lockedReason();
    return {};
}

bool NpuSetupController::canInstall() const
{
    return pin() != nullptr && !locked() && m_state != QLatin1String("driver") && m_state != QLatin1String("access")
           && m_state != QLatin1String("windriver") && m_state != QLatin1String("memlock") && m_state != QLatin1String("syslib");
}

bool NpuSetupController::canRemove() const
{
    return !locked() && (m_state == QLatin1String("ready") || m_state == QLatin1String("damaged") || m_state == QLatin1String("vcmissing"));
}

// --------------------------------------------------------------------------- the flow

void NpuSetupController::lockEverything()
{
    m_storageController.lock(QStringLiteral("npu-setup"), QStringLiteral("The NPU is being set up."));
    m_locked = true;
    m_run.setSetupBusy(true, QStringLiteral("The NPU is being set up. Start is off until it's done."));
    m_run.npuPack().setSetupRunning(true);
    emit lockedChanged();
}

void NpuSetupController::unlockEverything()
{
    if (!m_locked)
        return;
    m_locked = false;
    m_storageController.unlock(QStringLiteral("npu-setup"));
    m_run.setSetupBusy(false, {});
    m_run.npuPack().setSetupRunning(false);
    emit lockedChanged();
}

void NpuSetupController::setPhase(const QString &phase)
{
    m_phase = phase;
    emit phaseChanged();
    emit noticeChanged();
    emit lockedChanged();
}

void NpuSetupController::buildSteps()
{
    m_steps.clear();
    const RuntimePin *p = pin();
    if (!p)
        return;
    for (int i = 0; i < p->archives.size() && !m_vcOnly; ++i) {
        const RuntimeArchive &a = p->archives.at(i);
        m_steps.append({QStringLiteral("dl%1").arg(i), downloadLabel(*p, a, int(p->archives.size())), mbText(a.size), QStringLiteral("waiting"), a.size});
    }
    if (!m_vcOnly)
        m_steps.append({QStringLiteral("install"), QStringLiteral("Verify and install it"), {}, QStringLiteral("waiting"), 0});
    if (m_vcNeeded)
        m_steps.append({QStringLiteral("vc"), QStringLiteral("Install Microsoft's Visual C++ runtime"), {}, QStringLiteral("waiting"), 0});
    if (m_withModels)
        m_steps.append({QStringLiteral("models"), QStringLiteral("Download the test models"), mbText(m_modelsBytes), QStringLiteral("waiting"), m_modelsBytes});
    m_steps.append({QStringLiteral("check"), QStringLiteral("Check that the NPU responds"), {}, QStringLiteral("waiting"), 0});
}

int NpuSetupController::stepIndex(const QString &id) const
{
    for (int i = 0; i < m_steps.size(); ++i)
        if (m_steps.at(i).id == id)
            return i;
    return -1;
}

void NpuSetupController::setStep(const QString &id, const QString &state, const QString &value)
{
    const int i = stepIndex(id);
    if (i < 0)
        return;
    m_steps[i].state = state;
    if (!value.isNull())
        m_steps[i].value = value;
}

void NpuSetupController::begin()
{
    refresh();
    const RuntimePin *p = pin();
    if (!p || running() || m_run.running() || m_run.npuPack().locked())
        return;
    joinWorker();
    m_installDone = m_vcDone = m_modelsDone = false;
    m_rebootNeeded = false;
    m_vcOnly = m_state == QLatin1String("vcmissing");
    m_vcNeeded = m_vcOnly || (m_backend.vcMissing && m_backend.vcMissing(p->arch));
    if (m_vcOnly)
        m_installDone = true;   // the files are in: only the Visual C++ step is left, nothing is downloaded again
    // The models come along only when they are ticked and still missing (Reinstall leaves them alone).
    m_withModels = m_includeModels && m_modelsMissingBytes > 0;
    m_runtimeBytes = m_vcOnly ? 0 : p->downloadBytes();
    m_modelsBytes = m_withModels ? m_modelsMissingBytes : 0;
    m_runtimeDone = m_modelsDoneBytes = 0;
    m_failureLine = m_failureHint = m_failureDetails = m_failureLink = m_failureLinkText = m_failedStage = QString();
    buildSteps();
    m_dialogOpen = true;
    startWorker();
}

void NpuSetupController::startWorker()
{
    const RuntimePin *p = pin();
    if (!p)
        return;
    joinWorker();
    lockEverything();
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    m_cancelling = false;
    m_rateText.clear();
    m_gate.invalidate();
    m_clock.start();
    m_lastDone = m_runtimeDone + m_modelsDoneBytes;
    m_lastMs = 0;
    m_speed = 0;
    // The first step that isn't done yet is the one it is on.
    for (Step &s : m_steps)
        if (s.state == QLatin1String("failed"))
            s.state = QStringLiteral("waiting");
    setPhase(QStringLiteral("running"));
    emit progressChanged();

    // Everything the worker reads, copied here on the GUI thread.
    const RuntimePin pinCopy = *p;
    const Backend backend = m_backend;
    const NpuVendor vendor = m_vendor;
    const SystemSnapshot snapshot = m_snapshot ? m_snapshot() : SystemSnapshot{};
    bool packOk = false;
    const Pack pack = embeddedPack(vendor, &packOk);
    const QString source = m_settings.npuPackSource();
    const QString cache = m_storage.dataDir();
    const bool installDone = m_installDone, vcDone = m_vcDone, vcNeeded = m_vcNeeded, modelsDone = m_modelsDone, withModels = m_withModels && packOk;
    const auto cancel = m_cancel;

    m_thread = QThread::create([=, this] {
        const CancelFn cancelled = [cancel] { return cancel->load(); };
        const auto post = [this](std::function<void()> f) { QMetaObject::invokeMethod(this, std::move(f), Qt::QueuedConnection); };
        InstallResult ir;
        ir.ok = true;
        FetchResult fr;
        fr.ok = true;
        const auto finish = [&](const QString &failed, const QString &checkError) {
            post([this, ir, fr, checkError, failed] { onFinished(ir, fr, checkError, failed); });
        };
        if (!installDone) {
            ir = backend.install(pinCopy, false, cancelled, [this, post](const InstallProgress &ip) { post([this, ip] { onInstallProgress(ip); }); });
        } else if (vcNeeded && !vcDone) {
            post([this] { onStage(QStringLiteral("vc")); });
            ir = backend.install(pinCopy, true, cancelled, [this, post](const InstallProgress &ip) { post([this, ip] { onInstallProgress(ip); }); });
        }
        if (!ir.ok) {
            finish(ir.kind == InstallError::VcRefused || ir.kind == InstallError::VcFailed ? QStringLiteral("vc") : QStringLiteral("install"), {});
            return;
        }
        if (withModels && !modelsDone) {
            post([this] { onStage(QStringLiteral("models")); });
            fr = backend.models(pack, source, cache, vendorId(vendor), cancelled, [this, post](const FetchProgress &fp) {
                post([this, fp] { onModelsProgress(fp); });
            });
            if (!fr.ok) {
                finish(QStringLiteral("models"), {});
                return;
            }
        }
        post([this] { onStage(QStringLiteral("check")); });
        QString err;
        if (backend.check) {
            err = backend.check(vendor, cancelled);
        } else {
            // The runtime was just installed: look again, then load it.
            err = realCheck(vendor, npu::detect(snapshot), snapshot, cancelled, pack, cache, pinCopy, backend.root);
        }
        if (cancelled()) {
            ir.ok = false;
            ir.kind = InstallError::Cancelled;
            finish(QStringLiteral("install"), {});
            return;
        }
        finish(err.isEmpty() ? QString() : QStringLiteral("check"), err);
    });
    m_thread->start();
}

void NpuSetupController::onStage(const QString &stage)
{
    if (m_phase != QLatin1String("running"))
        return;
    // Anything before the VC++ step, the models or the check is finished.
    for (const Step &s : m_steps)
        if (s.id.startsWith(QLatin1String("dl")) || s.id == QLatin1String("install"))
            setStep(s.id, QStringLiteral("done"));
    if (stage == QLatin1String("vc")) {
        setStep(QStringLiteral("vc"), QStringLiteral("doing"), QStringLiteral("Installing"));
    } else {
        m_installDone = true;
        m_vcDone = true;
        m_runtimeDone = m_runtimeBytes;
        if (m_vcNeeded)
            setStep(QStringLiteral("vc"), QStringLiteral("done"), QStringLiteral("Installed"));
        if (stage == QLatin1String("models")) {
            setStep(QStringLiteral("models"), QStringLiteral("doing"), QStringLiteral("0 of %1").arg(mbText(m_modelsBytes)));
        } else if (stage == QLatin1String("check")) {
            if (m_withModels) {
                setStep(QStringLiteral("models"), QStringLiteral("done"), mbText(m_modelsBytes));
                m_modelsDone = true;
                m_modelsDoneBytes = m_modelsBytes;
            }
            // AMD compiles the classifier here, once (Phase 4e §3): 18-35 s on Windows.
            setStep(QStringLiteral("check"), QStringLiteral("doing"),
                    vendor() == NpuVendor::Amd ? QStringLiteral("Preparing the NPU, up to a minute") : QStringLiteral("Waiting for the NPU"));
        }
    }
    emit progressChanged();
    emit noticeChanged();
}

void NpuSetupController::onInstallProgress(const InstallProgress &p)
{
    if (m_phase != QLatin1String("running"))
        return;
    const RuntimePin *pn = pin();
    if (!pn)
        return;
    if (p.step == QLatin1String("download")) {
        // Which archive: by its name. The ones before it are done.
        int at = -1;
        for (int i = 0; i < pn->archives.size(); ++i)
            if (pn->archives.at(i).name == p.what)
                at = i;
        if (at < 0)
            return;
        qint64 before = 0;
        for (int i = 0; i < at; ++i) {
            setStep(QStringLiteral("dl%1").arg(i), QStringLiteral("done"));
            before += pn->archives.at(i).size;
        }
        m_runtimeDone = p.done;
        const qint64 mine = std::clamp<qint64>(p.done - before, 0, pn->archives.at(at).size);
        setStep(QStringLiteral("dl%1").arg(at), QStringLiteral("doing"),
                QStringLiteral("%1 of %2").arg(mine / 1000000).arg(mbText(pn->archives.at(at).size)));
        // At most one change a second on the screen (the refresh's update budget).
        if (m_gate.isValid() && m_gate.elapsed() < m_progressMs)
            return;
        m_gate.start();
        updateRate(m_runtimeDone + m_modelsDoneBytes);
    } else if (p.step == QLatin1String("verify")) {
        for (int i = 0; i < pn->archives.size(); ++i)
            setStep(QStringLiteral("dl%1").arg(i), QStringLiteral("done"));
        m_runtimeDone = m_runtimeBytes;
        setStep(QStringLiteral("install"), QStringLiteral("doing"));
        m_rateText.clear();
    } else if (p.step == QLatin1String("vcruntime")) {
        onStage(QStringLiteral("vc"));
        return;
    }
    emit progressChanged();
    emit noticeChanged();
}

void NpuSetupController::onModelsProgress(const FetchProgress &p)
{
    if (m_phase != QLatin1String("running"))
        return;
    if (m_gate.isValid() && m_gate.elapsed() < m_progressMs)
        return;
    m_gate.start();
    m_modelsDoneBytes = std::min(p.doneBytes, m_modelsBytes);
    setStep(QStringLiteral("models"), QStringLiteral("doing"), QStringLiteral("%1 of %2").arg(m_modelsDoneBytes / 1000000).arg(mbText(m_modelsBytes)));
    updateRate(m_runtimeDone + m_modelsDoneBytes);
    emit progressChanged();
    emit noticeChanged();
}

void NpuSetupController::updateRate(qint64 done)
{
    const qint64 now = m_clock.elapsed();
    if (now > m_lastMs) {
        const double inst = double(done - m_lastDone) * 1000.0 / double(now - m_lastMs);
        m_speed = m_speed <= 0 ? inst : 0.5 * m_speed + 0.5 * inst;
    }
    m_lastDone = done;
    m_lastMs = now;
    if (m_speed <= 1000) {
        m_rateText.clear();
        return;
    }
    const double mbps = m_speed / 1e6;
    const QString speed = mbps < 10 ? QStringLiteral("%1 MB/s").arg(mbps, 0, 'f', 1) : QStringLiteral("%1 MB/s").arg(qRound(mbps));
    const double secs = double(m_runtimeBytes + m_modelsBytes - done) / m_speed;
    const QString left = secs < 90 ? QStringLiteral("about %1 s left").arg(std::max(5, int(std::round(secs / 5.0)) * 5))
                                   : QStringLiteral("about %1 min left").arg(int(std::round(secs / 60.0)));
    m_rateText = speed + QStringLiteral(" · ") + left;
}

void NpuSetupController::failWith(const QString &stage, const QString &line, const QString &hint, const QString &details, const QString &value)
{
    // The step it stopped on shows why; the ones after it wait.
    QString id = stage;
    if (stage == QLatin1String("install")) {
        // The one that was in progress; a failure before anything started (no room, a folder it won't use) is the first.
        id = m_steps.isEmpty() ? QStringLiteral("install") : m_steps.first().id;
        for (const Step &s : m_steps)
            if (s.state == QLatin1String("doing"))
                id = s.id;
    }
    if (stepIndex(id) < 0) {
        for (const Step &s : m_steps)
            if (s.state == QLatin1String("doing"))
                id = s.id;
    }
    setStep(id, QStringLiteral("failed"), value);
    m_failedStage = stage;
    m_failureLine = line;
    m_failureHint = hint;
    m_failureDetails = details;
    if (!details.isEmpty())
        m_run.appendLog(QStringLiteral("npu"), QStringLiteral("NPU setup: ") + line + QStringLiteral(" (") + details + QLatin1Char(')'));
    setPhase(QStringLiteral("failed"));
    m_dialogOpen = true;   // a failure in the background comes forward
    emit phaseChanged();
    emit progressChanged();
}

void NpuSetupController::onFinished(const InstallResult &r, const FetchResult &models, const QString &checkError, const QString &failedStage)
{
    joinWorker();
    unlockEverything();
    m_rebootNeeded = r.rebootNeeded;
    if (r.filesInstalled)
        m_installDone = true;

    // Cancelled: back to where it started; nothing is left half-written (the installer and the fetcher clean up).
    if (r.kind == InstallError::Cancelled || models.kind == FetchError::Cancelled) {
        m_steps.clear();
        m_installDone = m_vcDone = m_modelsDone = false;
        m_dialogOpen = false;
        m_cancelling = false;
        m_runtimeDone = m_modelsDoneBytes = 0;
        setPhase(QStringLiteral("idle"));
        refresh();
        emit progressChanged();
        return;
    }
    m_cancelling = false;

    if (failedStage.isEmpty()) {
        for (Step &s : m_steps) {
            s.state = QStringLiteral("done");
            if (s.id == QLatin1String("vc") && s.value.isEmpty())
                s.value = QStringLiteral("Installed");
        }
        const int check = stepIndex(QStringLiteral("check"));
        if (check >= 0)
            m_steps[check].value = QStringLiteral("Responding");
        const int inst = stepIndex(QStringLiteral("install"));
        if (inst >= 0)
            m_steps[inst].value = QStringLiteral("Done");
        m_installDone = m_vcDone = m_modelsDone = true;
        m_runtimeDone = m_runtimeBytes;
        m_modelsDoneBytes = m_modelsBytes;
        m_rateText.clear();
        m_notNow = false;
        if (!m_dialogOpen) {
            // It finished in the background: no window jumps up; the card is ready and the Notice is gone.
            m_steps.clear();
            m_phase = QStringLiteral("idle");
        }
        setPhase(m_phase == QLatin1String("idle") ? QStringLiteral("idle") : QStringLiteral("done"));
        // The earlier runtime's `.old` folder goes now (a file the install or the check had open could keep it until now), not at next start.
        npu::cleanStaleRuntimeFolders(m_backend.root);
        refresh();
        m_run.npuPack().refresh();
        m_run.refreshProbes();
        emit progressChanged();
        emit finished();
        return;
    }

    m_rateText.clear();
    if (failedStage == QLatin1String("models")) {
        QString hint = QStringLiteral("The NPU runtime is installed. Try again picks up where the download stopped.");
        failWith(failedStage, models.message, hint, models.detail, QStringLiteral("Failed"));
    } else if (failedStage == QLatin1String("check")) {
        // The engine's own words (the worker's init error, the failed check) are the line, not only the details below it.
        failWith(failedStage,
                 checkError.isEmpty() ? QStringLiteral("The runtime is installed, but the NPU didn't respond.")
                                      : QStringLiteral("The runtime is installed, but the NPU didn't respond: %1").arg(checkError.left(300)),
                 QStringLiteral("Try again, or close this and run the NPU test for the full message."), checkError, QStringLiteral("No response"));
    } else if (r.kind == InstallError::VcRefused || r.kind == InstallError::VcFailed) {
        const bool refused = r.kind == InstallError::VcRefused;
        // The files are in (the installer says so): the steps before this one are done, whatever it reported.
        for (const Step &st : m_steps)
            if (st.id.startsWith(QLatin1String("dl")) || st.id == QLatin1String("install"))
                setStep(st.id, QStringLiteral("done"));
        failWith(QStringLiteral("vc"), r.message,
                 QStringLiteral("The NPU runtime itself is installed. Try again repeats only this step."),
                 r.detail, refused ? QStringLiteral("Refused") : QStringLiteral("Failed"));
        m_failureLink = kVcLink;
        m_failureLinkText = QStringLiteral("Get Microsoft's Visual C++ runtime");
    } else {
        QString hint;
        QString value = QStringLiteral("Failed");
        switch (r.kind) {
        case InstallError::ArchiveSha:
        case InstallError::FileCheck:
            hint = QStringLiteral("This is usually a network that changes downloads. Try again on another network.");
            value = QStringLiteral("Wrong file");
            break;
        case InstallError::Download:
            hint = QStringLiteral("The other tests don't need this. Files that finished are kept, so Try again picks up where it stopped.");
            break;
        case InstallError::Unsafe:
            value = QStringLiteral("Wrong file");
            break;
        default:
            break;
        }
        failWith(QStringLiteral("install"), r.message, hint, r.detail, value);
        if (r.message.contains(QLatin1String("no longer offers"))) {
            m_failureLink = m_vendor == NpuVendor::Intel ? kIntelRuntimeLink : QString();
            m_failureLinkText = m_failureLink.isEmpty() ? QString() : QStringLiteral("Open the vendor's page");
        }
    }
    emit progressChanged();
}

void NpuSetupController::cancelSetup()
{
    if (!running() || m_cancelling)
        return;
    m_cancelling = true;
    if (m_cancel)
        m_cancel->store(true);
    emit phaseChanged();
    emit progressChanged();
}

void NpuSetupController::continueInBackground()
{
    if (!m_dialogOpen)
        return;
    m_dialogOpen = false;
    emit phaseChanged();
    emit noticeChanged();
}

void NpuSetupController::showProgress()
{
    if (!running() || m_dialogOpen)
        return;
    m_dialogOpen = true;
    emit phaseChanged();
    emit noticeChanged();
}

void NpuSetupController::tryAgain()
{
    if (m_phase != QLatin1String("failed") || m_run.running())
        return;
    m_failureLine = m_failureHint = m_failureDetails = m_failureLink = m_failureLinkText = QString();
    // What isn't done yet: after a refused Visual C++ prompt, only that step.
    startWorker();
}

void NpuSetupController::closeDialog()
{
    if (m_phase == QLatin1String("running"))
        return;
    m_dialogOpen = false;
    if (m_phase == QLatin1String("failed") || m_phase == QLatin1String("done")) {
        m_steps.clear();
        m_phase = QStringLiteral("idle");
        refresh();
    }
    emit phaseChanged();
    emit progressChanged();
    emit noticeChanged();
}

void NpuSetupController::notNow()
{
    m_notNow = true;
    emit noticeChanged();
}

void NpuSetupController::showHostHelp()
{
    m_hostDialog = m_state == QLatin1String("access")   ? QStringLiteral("access")
                   : m_state == QLatin1String("driver") ? QStringLiteral("driver")
                   : m_state == QLatin1String("memlock") ? QStringLiteral("memlock")
                   : m_state == QLatin1String("syslib") ? QStringLiteral("syslib")
                                                        : QString();
    emit hostDialogChanged();
}

void NpuSetupController::closeHostDialog()
{
    m_hostDialog.clear();
    emit hostDialogChanged();
}

void NpuSetupController::reinstall()
{
    if (!canInstall())
        return;
    const bool keep = m_includeModels;
    m_includeModels = false;   // Reinstall touches the runtime only
    begin();
    m_includeModels = keep;
}

void NpuSetupController::removeRuntime()
{
    const RuntimePin *p = pin();
    if (!p || !canRemove())
        return;
    npu::removeInstalledRuntime(*p, m_backend.root);
    refresh();
    emit lockedChanged();
}

// --------------------------------------------------------------------------- tests and pictures

QVector<RuntimePin> NpuSetupController::samplePinsForTest()
{
    const auto make = [](NpuVendor vendor, const QString &id, const QString &version, const QString &arch,
                         const QVector<QPair<QString, qint64>> &archives, qint64 installed) {
        RuntimePin p;
        p.vendor = vendor;
        p.os = QStringLiteral("windows");
        p.arch = arch;
        p.id = id;
        p.version = version;
        p.engineDir = QStringLiteral("bin");
        for (const auto &a : archives)
            p.archives.append({a.first, QStringLiteral("https://example.invalid/") + a.first, QStringLiteral("zip"), QString(64, QLatin1Char('a')), a.second});
        p.files.append({0, QStringLiteral("bin/runtime.dll"), QStringLiteral("bin/runtime.dll"), QString(64, QLatin1Char('b')), installed});
        return p;
    };
    return {make(NpuVendor::Intel, QStringLiteral("openvino-genai"), QStringLiteral("2026.4.1"), QStringLiteral("x86_64"),
                 {{QStringLiteral("openvino-genai-2026.4.1.zip"), 254000000}}, 254000000),
            make(NpuVendor::Amd, QStringLiteral("ryzenai"), QStringLiteral("1.9.0"), QStringLiteral("x86_64"),
                 {{QStringLiteral("RyzenAI_Deployment.1.9.0.nupkg"), 289000000}}, 330000000),
            make(NpuVendor::Qualcomm, QStringLiteral("onnxruntime-qnn"), QStringLiteral("1.30.0"), QStringLiteral("arm64"),
                 {{QStringLiteral("onnxruntime-1.30.0-win-arm64.zip"), 84000000},
                  {QStringLiteral("onnxruntime-qnn-2.9.0-win-arm64.zip"), 65000000},
                  {QStringLiteral("geniex-0.13.0-windows-arm64.zip"), 99000000}}, 155000000)};
}

void NpuSetupController::clearScenarioForTest()
{
    joinWorker();
    unlockEverything();
    m_scenario = false;
    m_steps.clear();
    m_phase = QStringLiteral("idle");
    m_dialogOpen = false;
    m_hostDialog.clear();
    m_notNow = false;
    m_installDone = m_vcDone = m_modelsDone = false;
    m_failureLine = m_failureHint = m_failureDetails = m_failureLink = m_failureLinkText = m_failedStage = QString();
    m_rateText.clear();
    emit phaseChanged();
    emit progressChanged();
    refresh();
}

void NpuSetupController::setScenarioForTest(const QString &scenario, NpuVendor vendor, double doneMb)
{
    m_scenario = true;
    m_vendor = vendor;
    m_deviceName = vendorName() + QStringLiteral(" NPU");
    m_notNow = false;
    m_hostDialog.clear();
    const RuntimePin *p = pin();
    m_withModels = m_includeModels;
    // AMD's two models: the classifier (about 100 MB) and the 1B LLM (1.9 GB).
    m_modelsMissingBytes = vendor == NpuVendor::Qualcomm ? 670000000 : vendor == NpuVendor::Amd ? 2000000000 : 669000000;
    m_vcNeeded = vendor == NpuVendor::Qualcomm;
    m_runtimeBytes = p ? p->downloadBytes() : 0;
    m_modelsBytes = m_withModels ? m_modelsMissingBytes : 0;
    m_runtimeDone = m_modelsDoneBytes = 0;
    m_steps.clear();
    m_failureLine = m_failureHint = m_failureDetails = m_failureLink = m_failureLinkText = m_failedStage = QString();
    m_rateText.clear();
    QString state = QStringLiteral("missing");
    QString phase = QStringLiteral("idle");
    m_problemPath.clear();
    if (scenario == QLatin1String("ready") || scenario == QLatin1String("other") || scenario == QLatin1String("damaged") ||
        scenario == QLatin1String("driver") || scenario == QLatin1String("access") || scenario == QLatin1String("memlock") || scenario == QLatin1String("syslib") || scenario == QLatin1String("missing") ||
        scenario == QLatin1String("unsafe") || scenario == QLatin1String("windriver") || scenario == QLatin1String("vcmissing")) {
        state = scenario;
        if (scenario == QLatin1String("memlock"))
            m_problemPath = QStringLiteral("8 MB");
        if (scenario == QLatin1String("syslib"))
            m_problemPath = QStringLiteral("libncurses.so.6");
        if (scenario == QLatin1String("unsafe"))
            m_problemPath = QStringLiteral("C:\\ProgramData\\Syntheon\\runtimes\\intel\\openvino-genai-2026.4.1");
    }
    else
        phase = scenario == QLatin1String("done") ? QStringLiteral("done") : QStringLiteral("running");

    const qint64 done = qint64(doneMb * 1e6);
    const auto runtimeSteps = [&] {
        buildSteps();
    };
    if (scenario == QLatin1String("running") || scenario == QLatin1String("background")) {
        runtimeSteps();
        // The runtime is in; the models are coming (the picture in the mockup: 412 of 923 MB).
        for (Step &s : m_steps) {
            if (s.id.startsWith(QLatin1String("dl")) || s.id == QLatin1String("install"))
                s.state = QStringLiteral("done");
            if (s.id == QLatin1String("install"))
                s.value = QStringLiteral("Done");
            if (s.id == QLatin1String("vc")) {
                s.state = QStringLiteral("done");
                s.value = QStringLiteral("Installed");
            }
            if (s.id == QLatin1String("models")) {
                s.state = QStringLiteral("doing");
                s.value = QStringLiteral("%1 of %2").arg(std::max<qint64>(0, done - m_runtimeBytes) / 1000000).arg(mbText(m_modelsBytes));
            }
        }
        m_runtimeDone = m_runtimeBytes;
        m_modelsDoneBytes = std::clamp<qint64>(done - m_runtimeBytes, 0, m_modelsBytes);
        m_rateText = QStringLiteral("18 MB/s · about 30 s left");
        m_dialogOpen = scenario == QLatin1String("running");
    } else if (scenario == QLatin1String("checking")) {
        // Everything is in; the last step is on: AMD compiles its classifier once, "up to a minute".
        runtimeSteps();
        for (Step &s : m_steps) {
            s.state = s.id == QLatin1String("check") ? QStringLiteral("doing") : QStringLiteral("done");
            if (s.id == QLatin1String("install"))
                s.value = QStringLiteral("Done");
            if (s.id == QLatin1String("check"))
                s.value = vendor == NpuVendor::Amd ? QStringLiteral("Preparing the NPU, up to a minute") : QStringLiteral("Waiting for the NPU");
        }
        m_runtimeDone = m_runtimeBytes;
        m_modelsDoneBytes = m_modelsBytes;
        m_dialogOpen = true;
    } else if (scenario == QLatin1String("done")) {
        runtimeSteps();
        for (Step &s : m_steps) {
            s.state = QStringLiteral("done");
            if (s.id == QLatin1String("install"))
                s.value = QStringLiteral("Done");
            if (s.id == QLatin1String("vc"))
                s.value = QStringLiteral("Installed");
            if (s.id == QLatin1String("check"))
                s.value = QStringLiteral("Responding");
        }
        m_runtimeDone = m_runtimeBytes;
        m_modelsDoneBytes = m_modelsBytes;
        m_dialogOpen = true;
        state = QStringLiteral("ready");
    } else if (scenario == QLatin1String("vc-refused") || scenario == QLatin1String("check-failed")) {
        runtimeSteps();
        for (Step &s : m_steps) {
            s.state = QStringLiteral("done");
            if (s.id == QLatin1String("install"))
                s.value = QStringLiteral("Done");
        }
        m_runtimeDone = m_runtimeBytes;
        m_dialogOpen = true;
        state = QStringLiteral("ready");
        m_phase = QStringLiteral("failed");
        if (scenario == QLatin1String("vc-refused")) {
            const int vc = stepIndex(QStringLiteral("vc"));
            if (vc >= 0) {
                m_steps[vc].state = QStringLiteral("failed");
                m_steps[vc].value = QStringLiteral("Refused");
            }
            for (Step &s : m_steps)
                if (s.id == QLatin1String("models") || s.id == QLatin1String("check"))
                    s.state = QStringLiteral("waiting");
            m_failedStage = QStringLiteral("vc");
            m_failureLine = QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't install it.");
            m_failureHint = QStringLiteral("The NPU runtime itself is installed. Try again repeats only this step.");
            m_failureLink = kVcLink;
            m_failureLinkText = QStringLiteral("Get Microsoft's Visual C++ runtime");
            m_failureDetails = QStringLiteral("the installer was refused · error 1223");
        } else {
            const int c = stepIndex(QStringLiteral("check"));
            if (c >= 0) {
                m_steps[c].state = QStringLiteral("failed");
                m_steps[c].value = QStringLiteral("No response");
            }
            m_failedStage = QStringLiteral("check");
            m_failureLine = QStringLiteral("The runtime is installed, but the NPU didn't respond.");
            m_failureHint = QStringLiteral("Try again, or close this and run the NPU test for the full message.");
            m_failureDetails = QStringLiteral("Failed to compile the classify model on NPU");
        }
    } else if (scenario == QLatin1String("sha-mismatch")) {
        runtimeSteps();
        const int last = p ? int(p->archives.size()) - 1 : 0;
        for (int i = 0; i < m_steps.size(); ++i) {
            Step &s = m_steps[i];
            if (s.id.startsWith(QLatin1String("dl")) && s.id != QStringLiteral("dl%1").arg(last))
                s.state = QStringLiteral("done");
            if (s.id == QStringLiteral("dl%1").arg(last)) {
                s.state = QStringLiteral("failed");
                s.value = QStringLiteral("Wrong file");
            }
        }
        m_runtimeDone = m_runtimeBytes - (p && !p->archives.isEmpty() ? p->archives.last().size : 0);
        m_dialogOpen = true;
        m_phase = QStringLiteral("failed");
        m_failedStage = QStringLiteral("install");
        m_failureLine = QStringLiteral("The download from %1 didn't match the tested version, so nothing was installed.").arg(vendorName());
        m_failureHint = QStringLiteral("This is usually a network that changes downloads. Try again on another network.");
        m_failureDetails = QStringLiteral("wanted 49c667e5…, got 0b7d1e20…");
    }
    m_phase = m_phase == QLatin1String("failed") ? m_phase : phase;
    m_state = state;
    if (m_phase == QLatin1String("running") && !m_locked) {
        // The pictures show the locked rows too.
        m_locked = true;
        m_run.setSetupBusy(true, QStringLiteral("The NPU is being set up. Start is off until it's done."));
        m_run.npuPack().setSetupRunning(true);
    }
    emit phaseChanged();
    emit progressChanged();
    emit noticeChanged();
    emit stateChanged();
    emit includeModelsChanged();
    emit lockedChanged();
}

} // namespace sb
