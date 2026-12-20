// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU runtime setup controller (Phase 4d §4.3, §4.6, §8) with a fake installer, a fake model download and
// a fake "does the NPU answer" check: the steps and their order, progress at most once a second, Start refused
// and the data folder and the NPU settings locked while it works, Cancel, the failures with Try again redoing
// only what isn't done (a refused Visual C++ prompt retries that step alone), "Not now", and Remove.
// No real installer, tar or network runs here.
#include "app/app_runtime.h"
#include "app/controllers/npu_setup_controller.h"
#include "tests/gpu/client/gpu_client.h"
#include "tests/npu/runtime/runtime_pins.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <memory>

using namespace sb;
using namespace sb::npu;

namespace {

// What the fakes did, read from the test thread (the fakes run on the worker).
struct Fake {
    std::atomic<int> installCalls{0}, vcOnlyCalls{0}, modelsCalls{0}, checkCalls{0};
    std::atomic<bool> hold{false};       // the installer waits here until released or cancelled
    std::atomic<bool> vcHold{false};     // the Visual C++-only call waits here until cancelled
    std::atomic<bool> checkHold{false};  // the "does the NPU answer" check waits here until cancelled
    std::atomic<int> burst{0};           // progress events the installer sends at once
    InstallResult installResult;         // what the installer returns (set before begin)
    FetchResult modelsResult;
    QString checkError;
    InstallResult vcResult;              // what the Visual C++-only call returns
    NpuDetect detected;                  // what detect() says
};

} // namespace

class TestNpuSetupController : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<AppRuntime> m_rt;
    Fake m_f;
    QVector<RuntimePin> m_pins;

    NpuSetupController &setup() { return m_rt->npuSetup(); }
    RunController &rc() { return m_rt->run(); }

    void start(bool vcNeeded = false)
    {
        sb::gpu::GpuClient::setWorkerForTests(QStringLiteral(SB_FAKE_GPUWORKER), {QStringLiteral("ok")});
        m_dir = std::make_unique<QTemporaryDir>();
        AppRuntime::Options o;
        o.smoke = true;
        o.settingsFile = m_dir->filePath(QStringLiteral("settings.ini"));
        o.dataFolder = m_dir->filePath(QStringLiteral("data"));
        m_rt = std::make_unique<AppRuntime>(o);
        m_rt->storageController().open();
        m_rt->startup().waitForRecovery();
        m_rt->app().start();
        rc().refreshProbes();
        QTRY_VERIFY_WITH_TIMEOUT(!rc().probing(), 20000);

        m_pins = NpuSetupController::samplePinsForTest();
        m_f.installCalls = m_f.vcOnlyCalls = m_f.modelsCalls = m_f.checkCalls = 0;
        m_f.hold = false;
        m_f.burst = 0;
        m_f.installResult = {};
        m_f.installResult.ok = true;
        m_f.installResult.filesInstalled = true;
        m_f.vcResult = m_f.installResult;
        m_f.modelsResult = {};
        m_f.modelsResult.ok = true;
        m_f.checkError.clear();
        m_f.detected = {};
        m_f.detected.vendor = NpuVendor::Intel;
        m_f.detected.reason = NaReason::RuntimeMissing;

        NpuSetupController::Backend b;
        Fake *f = &m_f;
        const QVector<RuntimePin> *pins = &m_pins;
        b.pinFor = [pins](NpuVendor v) -> const RuntimePin * {
            for (const RuntimePin &p : *pins)
                if (p.vendor == v)
                    return &p;
            return nullptr;
        };
        b.detect = [f] { return f->detected; };
        b.vcMissing = [vcNeeded](const QString &) { return vcNeeded; };
        b.install = [f](const RuntimePin &pin, bool vcOnly, const CancelFn &cancelled,
                        const std::function<void(const InstallProgress &)> &progress) {
            if (vcOnly) {
                ++f->vcOnlyCalls;
                while (f->vcHold && !cancelled())
                    QThread::msleep(5);
                if (cancelled()) {
                    InstallResult r;
                    r.kind = InstallError::Cancelled;
                    r.filesInstalled = true;
                    r.message = QStringLiteral("Cancelled");
                    return r;
                }
                return f->vcResult;
            }
            ++f->installCalls;
            const RuntimeArchive &a = pin.archives.first();
            for (int i = 0; i < f->burst; ++i)
                progress({QStringLiteral("download"), a.size * i / f->burst, a.size, a.name});
            while (f->hold && !cancelled())
                QThread::msleep(5);
            if (cancelled()) {
                InstallResult r;
                r.kind = InstallError::Cancelled;
                r.message = QStringLiteral("Cancelled");
                return r;
            }
            // A refusal before anything is downloaded never gets as far as verifying.
            if (f->installResult.kind != InstallError::Local)
                progress({QStringLiteral("verify"), 0, 0, {}});
            return f->installResult;
        };
        b.models = [f](const Pack &, const QString &, const QString &, const QString &, const CancelFn &,
                       const std::function<void(const FetchProgress &)> &progress) {
            ++f->modelsCalls;
            progress({100000000, 669000000, 1, 16, QStringLiteral("x")});
            return f->modelsResult;
        };
        b.check = [f](NpuVendor, const CancelFn &cancelled) {
            ++f->checkCalls;
            while (f->checkHold && !cancelled())
                QThread::msleep(5);
            if (cancelled())
                return QStringLiteral("Cancelled");
            return f->checkError;
        };
        b.root = m_dir->filePath(QStringLiteral("rt"));
        setup().setBackendForTest(b);
        setup().setProgressIntervalMs(0);
    }

    QStringList stepStates() const
    {
        QStringList out;
        for (const QVariant &v : m_rt->npuSetup().steps())
            out << v.toMap().value(QStringLiteral("id")).toString() + QLatin1Char(':') + v.toMap().value(QStringLiteral("state")).toString();
        return out;
    }
    QString stepId(int i) const { return m_rt->npuSetup().steps().at(i).toMap().value(QStringLiteral("id")).toString(); }

private slots:
    void cleanup()
    {
        m_f.hold = false;
        m_f.vcHold = false;
        m_f.checkHold = false;
        if (m_rt)
            setup().waitForIdle();
        m_rt.reset();
        m_dir.reset();
    }

    void aMissingRuntimeNeedsSetupAndTheNoticeOffersIt()
    {
        start();
        QCOMPARE(setup().runtimeState(), QStringLiteral("missing"));
        QVERIFY(setup().needsSetup());
        QVERIFY(setup().noticeShown());
        QCOMPARE(setup().noticeTitle(), QStringLiteral("Set up your NPU to test it"));
        QCOMPARE(setup().noticePrimary(), QStringLiteral("Download and install"));
        QCOMPARE(setup().noticeSecondary(), QStringLiteral("Not now"));
        QCOMPARE(setup().runtimeSizeText(), QStringLiteral("254 MB"));
        QVERIFY(setup().noticeText().contains(QStringLiteral("923 MB, including the test models")));
    }

    void notNowHidesTheNoticeUntilTheNextLaunch()
    {
        start();
        QVERIFY(setup().noticeShown());
        setup().notNow();
        QVERIFY(!setup().noticeShown());
        setup().refresh();   // reading it again doesn't bring it back
        QVERIFY(!setup().noticeShown());
        QVERIFY(setup().needsSetup());   // the card still says "Set up first"
        // The next launch is a new controller: it shows again.
        cleanup();
        start();
        QVERIFY(setup().noticeShown());
    }

    void aReadyRuntimeNeedsNothing()
    {
        start();
        m_f.detected.reason = NaReason::None;
        m_f.detected.pinnedRuntime = true;
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("ready"));
        QVERIFY(!setup().needsSetup());
        QVERIFY(!setup().noticeShown());
        QCOMPARE(setup().runtimeStateText(), QStringLiteral("Ready"));
        // No folder on disk here, so the pin's own size stands in; with files, the real size is read (next test).
        QCOMPARE(setup().runtimeInfo(), QStringLiteral("254 MB · installed for everyone on this PC"));
        QVERIFY(setup().canRemove());
    }

    void theInstalledSizeIsTheRealFolderSize()
    {
        start();
        const QString folder = installFolder(m_pins.first(), m_dir->filePath(QStringLiteral("rt")));
        QVERIFY(QDir().mkpath(folder + QStringLiteral("/bin")));
        QFile f(folder + QStringLiteral("/bin/runtime.dll"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(3000000, 'x'));
        f.close();
        m_f.detected.reason = NaReason::None;
        m_f.detected.pinnedRuntime = true;
        setup().refresh();
        QCOMPARE(setup().runtimeInfo(), QStringLiteral("3 MB · installed for everyone on this PC"));
    }

    void noNpuMeansNothingToSetUp()
    {
        start();
        m_f.detected = {};   // vendor Null
        setup().refresh();
        QVERIFY(!setup().available());
        QVERIFY(!setup().noticeShown());
    }

    void theStepsRunInOrderAndEndDone()
    {
        start();
        setup().begin();
        QCOMPARE(setup().phase(), QStringLiteral("running"));
        QVERIFY(setup().dialogOpen());
        QCOMPARE(stepId(0), QStringLiteral("dl0"));
        QCOMPARE(stepId(1), QStringLiteral("install"));
        QCOMPARE(stepId(2), QStringLiteral("models"));
        QCOMPARE(stepId(3), QStringLiteral("check"));
        QSignalSpy finished(&setup(), &NpuSetupController::finished);
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(m_f.installCalls.load(), 1);
        QCOMPARE(m_f.modelsCalls.load(), 1);
        QCOMPARE(m_f.checkCalls.load(), 1);
        for (const QVariant &v : setup().steps())
            QCOMPARE(v.toMap().value(QStringLiteral("state")).toString(), QStringLiteral("done"));
        QCOMPARE(setup().dialogTitle(), QStringLiteral("Your NPU is ready"));
        // Everything is unlocked again.
        QVERIFY(!m_rt->storageController().locked());
        QVERIFY(!setup().locked());
    }

    void withTheTickOffTheModelsAreLeftOut()
    {
        start();
        setup().setIncludeModels(false);
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.modelsCalls.load(), 0);
        QCOMPARE(m_f.checkCalls.load(), 1);
        QCOMPARE(setup().steps().size(), 3);   // download, install, check
    }

    void aMissingVcRuntimeAddsItsStep()
    {
        start(true);
        setup().begin();
        QCOMPARE(stepId(2), QStringLiteral("vc"));
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.vcOnlyCalls.load(), 0);   // the installer's own call did it
    }

    void progressChangesAtMostOnceASecond()
    {
        start();
        setup().setProgressIntervalMs(1000);
        m_f.burst = 300;
        QSignalSpy progress(&setup(), &NpuSetupController::progressChanged);
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        // 300 byte reports came in within a few milliseconds; the screen saw a handful of changes (steps, not bytes).
        QVERIFY2(progress.count() < 20, qPrintable(QString::number(progress.count())));
    }

    void startIsRefusedAndEverythingLockedWhileItInstalls()
    {
        start();
        rc().clearSelection();
        rc().toggle(QStringLiteral("cpu"));
        QVERIFY(rc().canStart());
        m_f.hold = true;
        setup().begin();
        QTRY_COMPARE(m_f.installCalls.load(), 1);
        // Start is off and says why; a press is refused.
        QVERIFY(!rc().canStart());
        QVERIFY(rc().problems().contains(QStringLiteral("The NPU is being set up. Start is off until it's done.")));
        QVERIFY(!rc().start());
        QCOMPARE(rc().lastStartErrors().value(0), QStringLiteral("The NPU is being set up. Start is off until it's done."));
        QVERIFY(!rc().running());
        // The data folder can't be moved or cleared, and the NPU rows in Settings are locked.
        QVERIFY(m_rt->storageController().locked());
        QVERIFY(m_rt->storageController().lockedBy(QStringLiteral("npu-setup")));
        QVERIFY(setup().locked());
        QCOMPARE(setup().lockedReason(), QStringLiteral("The NPU is being set up"));
        QVERIFY(rc().npuPack().locked());
        QVERIFY(!setup().canInstall());
        QVERIFY(!setup().canRemove());
        // A second begin() while it runs does nothing.
        setup().begin();
        QCOMPARE(m_f.installCalls.load(), 1);
        // Let it finish: all of it unlocks.
        m_f.hold = false;
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QVERIFY(!m_rt->storageController().locked());
        QTRY_VERIFY_WITH_TIMEOUT(rc().canStart(), 20000);   // the probes read again after an install
        QVERIFY(!rc().npuPack().locked());
        rc().clearSelection();
    }

    void anInstallIsRefusedWhileATestRuns()
    {
        start();
        rc().npuPack().setRunning(true);   // what RunController tells it during a run
        QVERIFY(!setup().canInstall());
        QVERIFY(!setup().canRemove());
        setup().begin();
        QCOMPARE(setup().phase(), QStringLiteral("idle"));
        QCOMPARE(m_f.installCalls.load(), 0);
        rc().npuPack().setRunning(false);
        QVERIFY(setup().canInstall());
    }

    void cancelStopsAndLeavesNothingRunning()
    {
        start();
        m_f.hold = true;
        setup().begin();
        QTRY_COMPARE(m_f.installCalls.load(), 1);
        setup().cancelSetup();
        QVERIFY(setup().cancelling());
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("idle"), 10000);
        QVERIFY(!setup().dialogOpen());
        QVERIFY(setup().steps().isEmpty());
        QVERIFY(!m_rt->storageController().locked());
        QCOMPARE(m_f.modelsCalls.load(), 0);
        QVERIFY(setup().noticeShown());   // back where it started
    }

    void theBackgroundNoticeCarriesTheProgressAndShowBringsTheStepsBack()
    {
        start();
        m_f.hold = true;
        setup().begin();
        QTRY_COMPARE(m_f.installCalls.load(), 1);
        QVERIFY(!setup().noticeShown());   // the dialog is open
        setup().continueInBackground();
        QVERIFY(!setup().dialogOpen());
        QVERIFY(setup().noticeShown());
        QCOMPARE(setup().noticeTitle(), QStringLiteral("Setting up your NPU"));
        QCOMPARE(setup().noticePrimary(), QStringLiteral("Show"));
        QCOMPARE(setup().noticeSecondary(), QString());
        setup().showProgress();
        QVERIFY(setup().dialogOpen());
        QVERIFY(!setup().noticeShown());
        m_f.hold = false;
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
    }

    void aBackgroundSetupThatFinishesJustGoesQuiet()
    {
        start();
        m_f.hold = true;
        setup().begin();
        QTRY_COMPARE(m_f.installCalls.load(), 1);
        setup().continueInBackground();
        m_f.detected.reason = NaReason::None;
        m_f.detected.pinnedRuntime = true;
        m_f.hold = false;
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("idle"), 10000);
        QVERIFY(!setup().noticeShown());
        QCOMPARE(setup().runtimeState(), QStringLiteral("ready"));
    }

    void aBackgroundFailureComesForward()
    {
        start();
        m_f.hold = true;
        m_f.installResult.ok = false;
        m_f.installResult.kind = InstallError::Download;
        m_f.installResult.message = QStringLiteral("Can't reach github.com. Check your connection.");
        setup().begin();
        QTRY_COMPARE(m_f.installCalls.load(), 1);
        setup().continueInBackground();
        m_f.hold = false;
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("failed"), 10000);
        QVERIFY(setup().dialogOpen());
    }

    void aShaMismatchStopsAtTheDownloadAndTryAgainStartsOver()
    {
        start();
        m_f.installResult.ok = false;
        m_f.installResult.filesInstalled = false;
        m_f.installResult.kind = InstallError::ArchiveSha;
        m_f.installResult.message = QStringLiteral("The download from Intel didn't match the tested version, so nothing was installed.");
        m_f.installResult.detail = QStringLiteral("wanted aa, got bb");
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("failed"), 10000);
        QCOMPARE(setup().failureLine(), m_f.installResult.message);
        QVERIFY(setup().failureHint().contains(QStringLiteral("another network")));
        QCOMPARE(setup().failureDetails(), QStringLiteral("wanted aa, got bb"));
        QVERIFY(setup().dialogOpen());
        QVERIFY(!m_rt->storageController().locked());   // nothing is left locked after a failure
        QVERIFY(stepStates().contains(QStringLiteral("dl0:failed")) || stepStates().contains(QStringLiteral("install:failed")));
        QCOMPARE(m_f.modelsCalls.load(), 0);
        // Try again does the install again, this time well.
        m_f.installResult = {};
        m_f.installResult.ok = true;
        m_f.installResult.filesInstalled = true;
        setup().tryAgain();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.installCalls.load(), 2);
    }

    void aRefusedVcPromptSaysTheRuntimeIsInstalledAndOnlyThatStepIsRetried()
    {
        start(true);
        m_f.installResult.ok = false;
        m_f.installResult.kind = InstallError::VcRefused;
        m_f.installResult.filesInstalled = true;
        m_f.installResult.message = QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't install it.");
        m_f.installResult.detail = QStringLiteral("error 1223");
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("failed"), 10000);
        QCOMPARE(setup().failureLine(), m_f.installResult.message);
        QVERIFY(setup().failureHint().contains(QStringLiteral("runtime itself is installed")));
        QVERIFY(setup().failureHint().contains(QStringLiteral("repeats only this step")));
        QVERIFY(!setup().failureLink().isEmpty());
        QVERIFY(setup().dialogSubtitle().contains(QStringLiteral("the runtime is installed")));
        QVERIFY(stepStates().contains(QStringLiteral("vc:failed")));
        QVERIFY(stepStates().contains(QStringLiteral("install:done")));
        QVERIFY(stepStates().contains(QStringLiteral("dl0:done")));
        QCOMPARE(m_f.modelsCalls.load(), 0);
        QCOMPARE(m_f.checkCalls.load(), 0);
        // Try again: only the Visual C++ step, then the rest. The installer's file steps don't run again.
        setup().tryAgain();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.installCalls.load(), 1);
        QCOMPARE(m_f.vcOnlyCalls.load(), 1);
        QCOMPARE(m_f.modelsCalls.load(), 1);
        QCOMPARE(m_f.checkCalls.load(), 1);
    }

    void aNpuThatDoesNotAnswerKeepsTheRuntimeAndRetriesOnlyTheCheck()
    {
        start();
        m_f.checkError = QStringLiteral("Failed to compile the model");
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("failed"), 10000);
        // the engine's own words are in the line, not only below it
        QCOMPARE(setup().failureLine(), QStringLiteral("The runtime is installed, but the NPU didn't respond: Failed to compile the model"));
        QCOMPARE(setup().failureDetails(), QStringLiteral("Failed to compile the model"));
        QVERIFY(stepStates().contains(QStringLiteral("check:failed")));
        QVERIFY(stepStates().contains(QStringLiteral("models:done")));
        m_f.checkError.clear();
        setup().tryAgain();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.installCalls.load(), 1);   // not downloaded again
        QCOMPARE(m_f.modelsCalls.load(), 1);
        QCOMPARE(m_f.checkCalls.load(), 2);
    }

    void aFailedModelDownloadKeepsTheRuntime()
    {
        start();
        m_f.modelsResult.ok = false;
        m_f.modelsResult.kind = FetchError::Offline;
        m_f.modelsResult.message = QStringLiteral("Can't reach github.com. Check your connection.");
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("failed"), 10000);
        QCOMPARE(setup().failureLine(), m_f.modelsResult.message);
        QVERIFY(stepStates().contains(QStringLiteral("models:failed")));
        QVERIFY(stepStates().contains(QStringLiteral("install:done")));
        m_f.modelsResult = {};
        m_f.modelsResult.ok = true;
        setup().tryAgain();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.installCalls.load(), 1);
        QCOMPARE(m_f.modelsCalls.load(), 2);
    }

    void closingAFailureGoesBackToIdle()
    {
        start();
        m_f.installResult.ok = false;
        m_f.installResult.kind = InstallError::Unpack;
        m_f.installResult.message = QStringLiteral("Couldn't unpack the runtime.");
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("failed"), 10000);
        setup().closeDialog();
        QCOMPARE(setup().phase(), QStringLiteral("idle"));
        QVERIFY(!setup().dialogOpen());
        QVERIFY(setup().steps().isEmpty());
        QVERIFY(setup().noticeShown());   // still not installed: the Notice is back
    }

    void anUnsafeFolderIsItsOwnStateAndTheInstallerSaysSoOnItsFirstStep()
    {
        start();
        m_f.detected.reason = NaReason::RuntimeUnsafeFolder;
        m_f.detected.problemPath = QStringLiteral("C:\\ProgramData\\Syntheon\\runtimes\\intel\\openvino-genai-2026.4.1");
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("unsafe"));
        QVERIFY(!setup().needsSetup());      // not the missing or damaged paths: no Reinstall nudge
        QVERIFY(!setup().noticeShown());
        QCOMPARE(setup().runtimeStateText(), QStringLiteral("Folder not safe"));
        QVERIFY(setup().runtimeProblem().startsWith(QStringLiteral("The folder C:\\ProgramData\\Syntheon")));
        QVERIFY(setup().runtimeProblem().contains(QStringLiteral("Delete that folder as an administrator")));
        QVERIFY(setup().runtimeInfo().isEmpty());
        QVERIFY(!setup().canRemove());       // no app-side Remove
        QVERIFY(setup().canInstall());       // Download and install is the follow-up
        // The installer still refuses while the folder is wrong: that message is the failed step.
        m_f.installResult.ok = false;
        m_f.installResult.kind = InstallError::Local;
        m_f.installResult.filesInstalled = false;
        m_f.installResult.message = QStringLiteral("The runtime folder can be changed by accounts that aren't administrators, so Syntheon won't install into it.");
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("failed"), 10000);
        QCOMPARE(setup().failureLine(), m_f.installResult.message);
        QVERIFY(stepStates().contains(QStringLiteral("dl0:failed")));   // the first step, nothing had started
    }

    // A Windows PC without the NPU's driver: Windows' own words and no button; never the Linux notice or commands.
    void aWindowsDriverMissingIsNotTheLinuxNotice()
    {
        start();
        m_pins[0].os = QStringLiteral("windows");
        m_f.detected.reason = NaReason::DriverMissing;
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("windriver"));
        QVERIFY(!setup().needsSetup());
        QVERIFY(setup().noticeShown());
        QCOMPARE(setup().noticeTitle(), QStringLiteral("Your NPU needs a driver"));
        QVERIFY2(setup().noticeText().contains(QStringLiteral("Windows Update")) && setup().noticeText().contains(QStringLiteral("PC maker")),
                 qPrintable(setup().noticeText()));
        QVERIFY(!setup().noticeText().contains(QStringLiteral("Linux")));
        QCOMPARE(setup().noticePrimary(), QString());   // no button
        QVERIFY(!setup().canInstall());
        QCOMPARE(setup().runtimeStateText(), QStringLiteral("Driver needed"));
        setup().showHostHelp();
        QCOMPARE(setup().hostDialog(), QString());      // none of the Linux commands
        // The same detection on Linux is the Linux notice.
        m_pins[0].os = QStringLiteral("linux");
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("driver"));
        QCOMPARE(setup().noticePrimary(), QStringLiteral("Show how"));
    }

    // The files are installed and Microsoft's Visual C++ runtime isn't (a refused or failed step, found again later):
    // set up as that one step, with nothing downloaded again.
    void aMissingVcRuntimeAfterAnInstalledRuntimeIsOnlyTheVcStep()
    {
        start();
        m_f.detected.reason = NaReason::RuntimeVcMissing;
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("vcmissing"));
        QVERIFY(setup().needsSetup());
        QVERIFY(setup().noticeShown());
        QCOMPARE(setup().noticeTitle(), QStringLiteral("One more part to install"));
        QVERIFY(setup().noticeText().contains(QStringLiteral("Visual C++")));
        QCOMPARE(setup().noticePrimary(), QStringLiteral("Install"));
        QCOMPARE(setup().installLabel(), QStringLiteral("Install"));
        // Only the Visual C++ download is left: its size, not the runtime's.
        const VcRedistPin *vc = vcRedistPinFor(m_pins[0].arch);
        QVERIFY(vc);
        const QString vcMb = QStringLiteral("%1 MB").arg(std::max<qint64>(1, (vc->size + 500000) / 1000000));
        QCOMPARE(setup().runtimeSizeText(), vcMb);
        QCOMPARE(setup().runtimeInfo(), vcMb + QStringLiteral(" to download"));
        setup().setIncludeModels(false);
        QCOMPARE(setup().totalSizeText(), vcMb);   // not the runtime's 254 MB
        setup().setIncludeModels(true);
        QVERIFY(setup().totalSizeText() != QStringLiteral("254 MB"));   // the models, if any, are added to the Visual C++ size
        if (!setup().modelsNeeded())
            QCOMPARE(setup().totalSizeText(), vcMb);
        QVERIFY(!setup().noticeText().contains(QStringLiteral("administrator")));
        QCOMPARE(setup().runtimeStateText(), QStringLiteral("Needs one more part"));
        QVERIFY(setup().canInstall());
        QVERIFY(setup().canRemove());
        setup().begin();
        QCOMPARE(stepId(0), QStringLiteral("vc"));   // no download or install step
        for (const QVariant &v : setup().steps())
            QVERIFY(!v.toMap().value(QStringLiteral("id")).toString().startsWith(QStringLiteral("dl")));
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.installCalls.load(), 0);   // not downloaded again
        QCOMPARE(m_f.vcOnlyCalls.load(), 1);
        QCOMPARE(m_f.checkCalls.load(), 1);
        // Once it is there the detection says ready and the label goes back.
        m_f.detected.reason = NaReason::None;
        m_f.detected.pinnedRuntime = true;
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("ready"));
    }

    // Cancel at the Visual C++ step: back to where it started, nothing running or locked; the next setup is that step alone.
    void cancellingAtTheVcStepLeavesNothingRunningAndRetriesOnlyThatStep()
    {
        start();
        m_f.vcHold = true;
        m_f.detected.reason = NaReason::RuntimeVcMissing;   // the files are in; Visual C++ isn't
        setup().refresh();
        setup().begin();
        QTRY_VERIFY_WITH_TIMEOUT(m_f.vcOnlyCalls.load() >= 1, 10000);   // the step is waiting for the administrator prompt
        QCOMPARE(setup().phase(), QStringLiteral("running"));
        setup().cancelSetup();
        QVERIFY(setup().cancelling());
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("idle"), 10000);
        QVERIFY(!setup().dialogOpen());
        QVERIFY(setup().steps().isEmpty());
        QVERIFY(!m_rt->storageController().locked());
        QCOMPARE(m_f.modelsCalls.load(), 0);
        QCOMPARE(m_f.checkCalls.load(), 0);
        QCOMPARE(setup().runtimeState(), QStringLiteral("vcmissing"));   // still says so: nothing was changed
        QVERIFY(setup().noticeShown());
        // The next setup is that one step again, and nothing is downloaded.
        m_f.vcHold = false;
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("done"), 10000);
        QCOMPARE(m_f.installCalls.load(), 0);
        QCOMPARE(m_f.vcOnlyCalls.load(), 2);
    }

    // Cancel while the NPU check runs: stops, nothing locked, no failure dialog.
    void cancellingTheNpuCheckGoesBackToIdle()
    {
        start();
        m_f.checkHold = true;
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(m_f.checkCalls.load(), 1, 10000);
        setup().cancelSetup();
        QTRY_COMPARE_WITH_TIMEOUT(setup().phase(), QStringLiteral("idle"), 10000);
        QVERIFY(setup().failureLine().isEmpty());
        QVERIFY(!setup().dialogOpen());
        QVERIFY(!m_rt->storageController().locked());
        QVERIFY(setup().noticeShown());
    }

    // The window closes (the app quits) in the middle of an install: the worker is told to stop, the app shuts down
    // without waiting for the download, and what it locked is released.
    void quittingInTheMiddleOfAnInstallStopsItAndUnlocks()
    {
        start();
        m_f.hold = true;
        setup().begin();
        QTRY_COMPARE_WITH_TIMEOUT(m_f.installCalls.load(), 1, 10000);
        QVERIFY(m_rt->storageController().locked());
        QElapsedTimer t;
        t.start();
        m_rt.reset();   // the runtime and its controllers go: the destructor cancels and joins the worker
        QVERIFY2(t.elapsed() < 5000, qPrintable(QString::number(t.elapsed())));
        m_dir.reset();
    }

    void aLinuxDriverOrAccessProblemIsAHostDialogNotAnInstall()
    {
        start();
        m_pins[0].os = QStringLiteral("linux");
        m_f.detected.reason = NaReason::DriverMissing;
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("driver"));
        QVERIFY(!setup().needsSetup());
        QVERIFY(setup().noticeShown());
        QCOMPARE(setup().noticePrimary(), QStringLiteral("Show how"));
        QVERIFY(!setup().canInstall());
        setup().showHostHelp();
        QCOMPARE(setup().hostDialog(), QStringLiteral("driver"));
        QCOMPARE(setup().driverCommands().size(), 2);
        setup().closeHostDialog();
        QCOMPARE(setup().hostDialog(), QString());
        m_f.detected.reason = NaReason::NoDeviceAccess;
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("access"));
        setup().showHostHelp();
        QCOMPARE(setup().hostDialog(), QStringLiteral("access"));
        QCOMPARE(setup().accessCommand(), QStringLiteral("sudo usermod -aG render $USER"));
        setup().closeHostDialog();
        // AMD on Linux (Phase 4e): locked memory and a system library, each with its own dialog and its one command
        m_f.detected.vendor = NpuVendor::Amd;
        m_f.detected.reason = NaReason::MemlockTooLow;
        m_f.detected.problemPath = QStringLiteral("8 MB");
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("memlock"));
        QCOMPARE(setup().noticeTitle(), QStringLiteral("Your account can't lock enough memory for the NPU yet"));
        QVERIFY2(setup().noticeText().contains(QStringLiteral("8 MB")), qPrintable(setup().noticeText()));
        QCOMPARE(setup().noticePrimary(), QStringLiteral("Show how"));
        QVERIFY(!setup().canInstall());
        setup().showHostHelp();
        QCOMPARE(setup().hostDialog(), QStringLiteral("memlock"));
        QCOMPARE(setup().hostDetail(), QStringLiteral("8 MB"));
        QVERIFY2(setup().memlockCommand().contains(QStringLiteral("/etc/security/limits.d/90-syntheon-npu.conf")), qPrintable(setup().memlockCommand()));
        QVERIFY(setup().memlockCommand().contains(QStringLiteral("memlock 1048576")));
        setup().closeHostDialog();
        m_f.detected.reason = NaReason::SystemLibraryMissing;
        m_f.detected.problemPath = QStringLiteral("libncurses.so.6");
        setup().refresh();
        QCOMPARE(setup().runtimeState(), QStringLiteral("syslib"));
        QVERIFY(setup().noticeText().contains(QStringLiteral("libncurses.so.6")));
        QVERIFY(!setup().canInstall());
        setup().showHostHelp();
        QCOMPARE(setup().hostDialog(), QStringLiteral("syslib"));
        QCOMPARE(setup().syslibCommand(), QStringLiteral("sudo apt install libncurses6"));
    }

    void removeDeletesTheInstalledFolderAndOnlyWhenNotLocked()
    {
        start();
        // A made-up installed runtime under the test root.
        const RuntimePin &pin = m_pins.first();
        const QString folder = installFolder(pin, m_dir->filePath(QStringLiteral("rt")));
        QVERIFY(QDir().mkpath(folder + QStringLiteral("/bin")));
        QFile f(folder + QStringLiteral("/bin/runtime.dll"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("x");
        f.close();
        m_f.detected.reason = NaReason::None;
        m_f.detected.pinnedRuntime = true;
        setup().refresh();
        QVERIFY(setup().canRemove());
        rc().npuPack().setRunning(true);
        setup().removeRuntime();   // locked: refused
        QVERIFY(QFileInfo::exists(folder));
        rc().npuPack().setRunning(false);
        setup().removeRuntime();
        QVERIFY(!QFileInfo::exists(folder));
    }
};

QTEST_MAIN(TestNpuSetupController)
#include "tst_npu_setup_controller.moc"
