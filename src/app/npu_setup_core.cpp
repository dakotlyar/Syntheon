// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/npu_setup_core.h"

#include "tests/npu/models/packs.h"
#include "tests/npu/npu_test.h"
#include "tests/npu/runtime/runtime_pins.h"

#include <QDir>

namespace sb {

using namespace sb::npu;

NpuSetupBackend realNpuSetupBackend()
{
    NpuSetupBackend b;
    b.install = [](const RuntimePin &pin, bool vcOnly, const CancelFn &cancelled,
                   const std::function<void(const InstallProgress &)> &progress) {
        const std::unique_ptr<Archiver> archiver = makeSystemArchiver();
        const std::unique_ptr<VcHost> vc = makeSystemVcHost();
        InstallOptions o;
        o.archiver = archiver.get();
        o.vcHost = vc.get();
        RuntimeInstaller installer(pin, o);
        return vcOnly ? installer.installVcRuntime(cancelled, progress) : installer.install(cancelled, progress);
    };
    b.vcMissing = [](const QString &arch) {
        const std::unique_ptr<VcHost> vc = makeSystemVcHost();
        return vc && !vc->present(arch) && vcRedistPinFor(arch) != nullptr;
    };
    b.models = [](const Pack &pack, const QString &source, const QString &cacheRoot, const QString &vendor, const CancelFn &cancelled,
                  const std::function<void(const FetchProgress &)> &progress) {
        PackFetcher fetcher(pack, source, cacheRoot);
        return fetcher.fetch(vendor, cancelled, progress);
    };
    b.pinFor = [](NpuVendor v) { return currentRuntimePin(v); };
    return b;
}

Pack embeddedNpuPack(NpuVendor vendor, bool *ok)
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

QString realNpuCheck(NpuVendor vendor, const NpuDetect &det, const SystemSnapshot &snapshot, const CancelFn &cancelled, const Pack &pack,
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

QString npuLicenseUrl(NpuVendor vendor)
{
    switch (vendor) {
    case NpuVendor::Amd: return QStringLiteral("https://ryzenai.docs.amd.com/en/latest/licenses.html");
    case NpuVendor::Qualcomm: return QStringLiteral("https://github.com/qualcomm/GenieX/blob/main/LICENSE");  // BSD-3-Clause
    default: return {};
    }
}

QString npuLicenseExtraUrl(NpuVendor vendor)
{
    return vendor == NpuVendor::Qualcomm ? QStringLiteral("https://github.com/onnxruntime/onnxruntime-qnn/blob/main/LICENSE") : QString();
}

QString npuLicenseLine(NpuVendor vendor)
{
    switch (vendor) {
    case NpuVendor::Amd: return QStringLiteral("AMD's Ryzen AI runtime is under AMD's license. Installing it means you accept it.");
    case NpuVendor::Qualcomm: return QStringLiteral("Qualcomm's AI runtime is under Qualcomm's license (its QNN libraries come from onnxruntime-qnn: %1). Installing it means you accept it.").arg(npuLicenseExtraUrl(vendor));
    default: return {};
    }
}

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

NpuSetupOutcome runNpuSetup(const NpuSetupBackend &backend, const RuntimePin &pin, NpuVendor vendor, const SystemSnapshot &snapshot, const Pack &pack,
                            const QString &packSource, const QString &cacheRoot, const NpuSetupSteps &steps, const CancelFn &cancelled,
                            const NpuSetupHooks &hooks)
{
    NpuSetupOutcome out;
    out.install.ok = true;
    out.models.ok = true;
    const auto stage = [&](const char *name) {
        if (hooks.onStage)
            hooks.onStage(QLatin1String(name));
    };
    const auto installProgress = [&](const InstallProgress &ip) {
        if (hooks.onInstall)
            hooks.onInstall(ip);
    };
    if (!steps.installDone) {
        out.install = backend.install(pin, false, cancelled, installProgress);
    } else if (steps.vcNeeded && !steps.vcDone) {
        stage("vc");
        out.install = backend.install(pin, true, cancelled, installProgress);
    }
    if (!out.install.ok) {
        out.failedStage = out.install.kind == InstallError::VcRefused || out.install.kind == InstallError::VcFailed ? QStringLiteral("vc")
                                                                                                                  : QStringLiteral("install");
        return out;
    }
    if (steps.withModels && !steps.modelsDone) {
        stage("models");
        out.models = backend.models(pack, packSource, cacheRoot, vendorId(vendor), cancelled, [&](const FetchProgress &fp) {
            if (hooks.onModels)
                hooks.onModels(fp);
        });
        if (!out.models.ok) {
            out.failedStage = QStringLiteral("models");
            return out;
        }
    }
    stage("check");
    // The runtime was just installed: look again, then load it.
    const QString err = backend.check ? backend.check(vendor, cancelled)
                                      : realNpuCheck(vendor, npu::detect(snapshot), snapshot, cancelled, pack, cacheRoot, pin, backend.root);
    if (cancelled()) {
        out.install.ok = false;
        out.install.kind = InstallError::Cancelled;
        out.failedStage = QStringLiteral("install");
        return out;
    }
    out.checkError = err;
    out.failedStage = err.isEmpty() ? QString() : QStringLiteral("check");
    return out;
}

} // namespace sb
