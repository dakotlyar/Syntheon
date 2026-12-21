// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/cli/cli_npu.h"

#include "core/redact.h"
#include "tests/npu/ids.h"
#include "tests/npu/runtime/runtime_pins.h"

#include <QElapsedTimer>

namespace sb::cli {

using namespace sb::npu;

namespace {

}

QString npuFetchHint(const NpuDetect &det)
{
    switch (det.reason) {
    case NaReason::RuntimeMissing:
    case NaReason::RuntimeDamaged:
    case NaReason::RuntimeVcMissing:
        return QStringLiteral("Add -f (--npu-fetch) to install it.");
    default:
        return {};
    }
}

NpuFetchOutcome fetchNpu(const NpuFetchRequest &rq)
{
    NpuFetchOutcome out;
    const auto say = [&](const QString &line) {
        if (rq.say)
            rq.say(line);
    };
    const NpuDetect det = rq.backend.detect();
    if (det.vendor == NpuVendor::Null)
        return out;  // no NPU: the probe says so
    const RuntimePin *pin = rq.backend.pinFor ? rq.backend.pinFor(det.vendor) : nullptr;
    if (!pin)
        return out;
    const QString vendor = vendorName(det.vendor);

    bool filesMissing = false, vcOnly = false;
    switch (det.reason) {
    case NaReason::None:
        break;
    case NaReason::RuntimeMissing:
    case NaReason::RuntimeDamaged:
        filesMissing = true;
        break;
    case NaReason::RuntimeVcMissing:
        vcOnly = true;
        break;
    case NaReason::MemlockTooLow:
        // The one root command is the person's to run, never this program's.
        out.note = reasonString(det.reason, {vendor, QString(), det.problemPath}) + QStringLiteral(" Run this as root, then sign in again: ")
                   + memlockCommand(QStringLiteral("$USER"));
        return out;
    default:
        return out;  // a driver, device access, an unsafe folder: nothing the command line sets up; the probe says it
    }

    // The pack: the full check (every file's hash), never the quick size check that the setup window shows.
    bool packOk = false;
    const Pack pack = embeddedNpuPack(det.vendor, &packOk);
    bool modelsNeeded = false;
    if (packOk) {
        const PackFetcher fetcher(pack, {}, rq.cacheRoot);
        modelsNeeded = !fetcher.check(vendorId(det.vendor), rq.cancelled).complete;
    }
    if (rq.cancelled && rq.cancelled())
        return out;
    if (!filesMissing && !vcOnly && !modelsNeeded)
        return out;  // nothing is missing: no network contact at all

    // A vendor's licence is accepted by that vendor's own switch, only when its runtime is about to be installed.
    // The switch stores nothing; the notice goes to stderr.
    if (filesMissing && det.vendor == NpuVendor::Amd) {
        if (!rq.acceptAmd) {
            out.note = QStringLiteral("AMD's runtime needs you to accept AMD's licence: add -A (--accept-amd-license). See %1").arg(npuLicenseUrl(NpuVendor::Amd));
            return out;
        }
        say(QStringLiteral("AMD's Ryzen AI runtime is under AMD's licence (%1). -A means you accept it.").arg(npuLicenseUrl(NpuVendor::Amd)));
    }
    if (filesMissing && det.vendor == NpuVendor::Qualcomm) {
        if (!rq.acceptQualcomm) {
            out.note = QStringLiteral("Qualcomm's runtime needs you to accept Qualcomm's licence: add -Q (--accept-qualcomm-license). See %1 (GenieX, BSD-3-Clause); the QNN libraries are under Qualcomm's licence, included in the runtime package as Qualcomm_LICENSE.pdf.")
                           .arg(npuLicenseUrl(NpuVendor::Qualcomm));
            return out;
        }
        say(QStringLiteral("Qualcomm's AI runtime is under Qualcomm's licence (GenieX, BSD-3-Clause; the QNN libraries are under Qualcomm's licence, Qualcomm_LICENSE.pdf in the runtime package). -Q means you accept them.").arg(npuLicenseUrl(NpuVendor::Qualcomm)));
    }

    NpuSetupSteps steps;
    steps.installDone = !filesMissing;
    steps.vcNeeded = vcOnly || (filesMissing && rq.backend.vcMissing && rq.backend.vcMissing(pin->arch));
    steps.withModels = modelsNeeded && packOk;

    // Progress, at most one line every 5 s.
    QElapsedTimer lastLine;
    lastLine.start();
    NpuSetupHooks hooks;
    hooks.onStage = [&](const QString &stage) {
        say(QStringLiteral("NPU setup: ") + (stage == QLatin1String("models") ? QStringLiteral("downloading the model pack")
                                             : stage == QLatin1String("check") ? QStringLiteral("checking that the NPU answers")
                                                                               : QStringLiteral("installing Microsoft's Visual C++ runtime")));
        lastLine.restart();
    };
    hooks.onInstall = [&](const InstallProgress &ip) {
        if (lastLine.elapsed() < 5000 && ip.step == QLatin1String("download"))
            return;
        say(QStringLiteral("NPU setup: %1 %2").arg(ip.step, ip.what));
        lastLine.restart();
    };
    hooks.onModels = [&](const FetchProgress &fp) {
        if (lastLine.elapsed() < 5000)
            return;
        say(QStringLiteral("NPU setup: model pack %1 of %2 MB").arg(fp.doneBytes / 1000000).arg(fp.totalBytes / 1000000));
        lastLine.restart();
    };
    say(QStringLiteral("NPU setup: %1 runtime%2%3")
            .arg(vendor, filesMissing ? QStringLiteral(" to install") : vcOnly ? QStringLiteral(" needs Visual C++") : QStringLiteral(" is in"),
                 steps.withModels ? QStringLiteral(", model pack to download") : QString()));

    const CancelFn cancelled = rq.cancelled ? rq.cancelled : CancelFn([] { return false; });
    const NpuSetupOutcome o = runNpuSetup(rq.backend, *pin, det.vendor, rq.snapshot, pack, rq.packSource, rq.cacheRoot, steps, cancelled, hooks);
    out.ran = o.install.filesInstalled || steps.withModels || !o.failedStage.isEmpty();
    if (o.failedStage.isEmpty())
        return out;
    QString why;
    if (o.failedStage == QLatin1String("models"))
        why = o.models.message;
    else if (o.failedStage == QLatin1String("check"))
        why = QStringLiteral("The runtime is installed, but the NPU didn't respond: %1").arg(o.checkError.left(300));
    else
        why = o.install.message;
    if (why.isEmpty())
        why = QStringLiteral("The NPU setup stopped (%1).").arg(o.failedStage);
    out.note = sb::redactUrls(why);
    return out;
}

} // namespace sb::cli
