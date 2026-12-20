// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/result.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/engine.h"
#include "tests/npu/models/pack_fetcher.h"
#include "tests/npu/runtime/runtime_installer.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include <atomic>
#include <functional>
#include <memory>

class QThread;

namespace sb {

class RunController;
class SettingsStore;
class Storage;
class StorageController;

// QML singleton "NpuSetup": installing the NPU's runtime from the vendor's own pages, and (when ticked) the
// test models and a check that the NPU answers (Phase 4d §4.3, §4.5, §4.6, §8). It runs RuntimeInstaller on
// a worker thread, reports progress at most once a second, locks Start, the data folder and the NPU rows in
// Settings while it works, and hands the Notice, the Welcome card, the card's status line, the setup dialog
// and the Settings row their words. Nothing here starts a test.
//
// phase: "idle" | "running" | "failed" | "done".
// runtimeState: "none" (no NPU this can set up) | "ready" | "other" (installed outside Syntheon) | "missing" |
//               "damaged" | "vcmissing" (Windows: the files are installed, Microsoft's Visual C++ runtime isn't: setup is that one
//               step) | "windriver" (Windows: the NPU's driver isn't installed: from Windows Update or the PC maker, nothing to
//               press) | "unsafe" (Windows: the runtime folder can be changed by non-administrators, so it isn't
//               loaded from; the person deletes it as an administrator, then installs) | "driver" | "access"
//               (Linux: what the OS needs first) | "memlock" | "syslib" (Linux, AMD: the account may lock too little memory;
//               a system library isn't there).
// The part of the setup's last step that needs the models (Phase 4d §14.3): every model file is checked against its pin (the full SHA-256,
// not only the size), then the engine, made by `makeTheEngine`, is started on the pack. A Qualcomm engine is first given what a test run
// gives it (the chip, the driver, all three models) or it could never start. "" if all is well or there are no models yet, else why not.
QString npuSetupModelCheck(npu::NpuVendor vendor, const npu::NpuDetect &det, const SystemSnapshot &snapshot, const std::function<bool()> &cancelled,
                           const npu::Pack &pack, const QString &cacheRoot,
                           const std::function<std::unique_ptr<npu::INpuEngine>(QString *)> &makeTheEngine, const QString &machineRoot = {},
                           bool forceStaging = false);

class NpuSetupController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(QString vendorName READ vendorName NOTIFY stateChanged)
    Q_PROPERTY(QString runtimeState READ runtimeState NOTIFY stateChanged)
    // The NPU can't be tested until a runtime is installed ("Set up first").
    Q_PROPERTY(bool needsSetup READ needsSetup NOTIFY stateChanged)
    // --- the Notice above the cards ---
    Q_PROPERTY(bool noticeShown READ noticeShown NOTIFY noticeChanged)
    Q_PROPERTY(QString noticeTitle READ noticeTitle NOTIFY noticeChanged)
    Q_PROPERTY(QString noticeText READ noticeText NOTIFY noticeChanged)
    Q_PROPERTY(QString noticePrimary READ noticePrimary NOTIFY noticeChanged)
    Q_PROPERTY(QString noticeSecondary READ noticeSecondary NOTIFY noticeChanged)
    // --- the Welcome card and the choice ---
    Q_PROPERTY(bool includeModels READ includeModels WRITE setIncludeModels NOTIFY includeModelsChanged)
    Q_PROPERTY(bool modelsNeeded READ modelsNeeded NOTIFY stateChanged)
    Q_PROPERTY(QString runtimeSizeText READ runtimeSizeText NOTIFY stateChanged)
    Q_PROPERTY(QString modelsSizeText READ modelsSizeText NOTIFY stateChanged)
    Q_PROPERTY(QString totalSizeText READ totalSizeText NOTIFY includeModelsChanged)
    // --- the setup dialog ---
    Q_PROPERTY(QString phase READ phase NOTIFY phaseChanged)
    Q_PROPERTY(bool dialogOpen READ dialogOpen NOTIFY phaseChanged)
    Q_PROPERTY(bool cancelling READ cancelling NOTIFY phaseChanged)
    Q_PROPERTY(QString dialogTitle READ dialogTitle NOTIFY phaseChanged)
    Q_PROPERTY(QString dialogSubtitle READ dialogSubtitle NOTIFY progressChanged)
    Q_PROPERTY(QVariantList steps READ steps NOTIFY progressChanged)
    Q_PROPERTY(QString progressText READ progressText NOTIFY progressChanged)
    Q_PROPERTY(QString rateText READ rateText NOTIFY progressChanged)
    Q_PROPERTY(double fraction READ fraction NOTIFY progressChanged)
    Q_PROPERTY(QString failureLine READ failureLine NOTIFY progressChanged)
    Q_PROPERTY(QString failureHint READ failureHint NOTIFY progressChanged)
    Q_PROPERTY(QString failureDetails READ failureDetails NOTIFY progressChanged)
    Q_PROPERTY(QString failureLink READ failureLink NOTIFY progressChanged)
    Q_PROPERTY(QString failureLinkText READ failureLinkText NOTIFY progressChanged)
    // --- Linux: what the OS needs first (§4.5) ---
    Q_PROPERTY(QString hostDialog READ hostDialog NOTIFY hostDialogChanged)   // "" | "driver" | "access" | "memlock" | "syslib"
    Q_PROPERTY(QStringList driverCommands READ driverCommands CONSTANT)
    Q_PROPERTY(QString driverUrl READ driverUrl CONSTANT)
    Q_PROPERTY(QString accessCommand READ accessCommand CONSTANT)
    Q_PROPERTY(QString memlockCommand READ memlockCommand CONSTANT)
    Q_PROPERTY(QString syslibCommand READ syslibCommand CONSTANT)
    Q_PROPERTY(QString hostDetail READ hostDetail NOTIFY stateChanged)   // what the memlock / syslib dialogs name: how much, or which library
    // --- Settings ---
    Q_PROPERTY(QString runtimeName READ runtimeName NOTIFY stateChanged)
    Q_PROPERTY(QString runtimeStateText READ runtimeStateText NOTIFY stateChanged)
    Q_PROPERTY(QString runtimeInfo READ runtimeInfo NOTIFY stateChanged)
    // Where the runtime goes, in words: "for everyone on this PC" (Windows: one admin-only folder) or "in your own Syntheon folder".
    // "unsafe" only: the reason in full, with the folder named.
    Q_PROPERTY(QString runtimeProblem READ runtimeProblem NOTIFY stateChanged)
    Q_PROPERTY(QString whereText READ whereText NOTIFY stateChanged)
    Q_PROPERTY(QString licenseText READ licenseText NOTIFY stateChanged)   // AMD: a line before Install; "" for the others
    Q_PROPERTY(QString licenseUrl READ licenseUrl NOTIFY stateChanged)
    // The install button's words: "Reinstall" (damaged, or ready), "Install" (only the Visual C++ runtime), else "Download and install".
    Q_PROPERTY(QString installLabel READ installLabel NOTIFY stateChanged)
    Q_PROPERTY(bool canInstall READ canInstall NOTIFY lockedChanged)
    Q_PROPERTY(bool canRemove READ canRemove NOTIFY lockedChanged)
    Q_PROPERTY(bool locked READ locked NOTIFY lockedChanged)
    Q_PROPERTY(QString lockedReason READ lockedReason NOTIFY lockedChanged)

public:
    // The system side, behind small functions so the tests run a fake installer and never a real one.
    struct Backend {
        // The whole install of the runtime (files, then the Visual C++ step), or only the Visual C++ step.
        std::function<npu::InstallResult(const npu::RuntimePin &, bool vcOnly, const npu::CancelFn &,
                                         const std::function<void(const npu::InstallProgress &)> &)> install;
        // Does the Visual C++ runtime need installing for this CPU ("x86_64" | "arm64")?
        std::function<bool(const QString &arch)> vcMissing;
        // The models: the pack's files into the data folder.
        std::function<npu::FetchResult(const npu::Pack &, const QString &source, const QString &cacheRoot, const QString &vendor,
                                       const npu::CancelFn &, const std::function<void(const npu::FetchProgress &)> &)> models;
        // "" when the NPU answered, else the reason (for the log and the dialog's details).
        std::function<QString(npu::NpuVendor, const npu::CancelFn &)> check;
        // The pin for a vendor on this PC.
        std::function<const npu::RuntimePin *(npu::NpuVendor)> pinFor;
        // detect() on this PC.
        std::function<npu::NpuDetect()> detect;
        QString root;   // the runtimes' parent (tests); "" = the real data location
    };

    NpuSetupController(SettingsStore &settings, Storage &storage, StorageController &storageController, RunController &run,
                       std::function<SystemSnapshot()> snapshot, QObject *parent = nullptr);
    ~NpuSetupController() override;

    bool available() const;
    QString vendorName() const;
    QString runtimeState() const { return m_state; }
    bool needsSetup() const;
    QString installLabel() const;
    bool noticeShown() const;
    QString noticeTitle() const;
    QString noticeText() const;
    QString noticePrimary() const;
    QString noticeSecondary() const;
    bool includeModels() const { return m_includeModels; }
    void setIncludeModels(bool on);
    bool modelsNeeded() const { return m_modelsMissingBytes > 0; }
    QString runtimeSizeText() const;
    QString modelsSizeText() const;
    QString totalSizeText() const;
    QString phase() const { return m_phase; }
    bool dialogOpen() const { return m_dialogOpen; }
    bool cancelling() const { return m_cancelling; }
    QString dialogTitle() const;
    QString dialogSubtitle() const;
    QVariantList steps() const;
    QString progressText() const;
    QString rateText() const { return m_rateText; }
    double fraction() const;
    QString failureLine() const { return m_failureLine; }
    QString failureHint() const { return m_failureHint; }
    QString failureDetails() const { return m_failureDetails; }
    QString failureLink() const { return m_failureLink; }
    QString failureLinkText() const { return m_failureLinkText; }
    QString hostDialog() const { return m_hostDialog; }
    QStringList driverCommands() const;
    QString driverUrl() const;
    QString accessCommand() const;
    QString memlockCommand() const;
    QString syslibCommand() const;
    QString hostDetail() const;
    QString runtimeName() const;
    QString runtimeStateText() const;
    QString runtimeInfo() const;
    QString whereText() const;
    QString licenseText() const;
    QString licenseUrl() const;
    QString runtimeProblem() const;
    bool canInstall() const;
    bool canRemove() const;
    bool locked() const;
    QString lockedReason() const;
    // Is something being installed right now? (RunController refuses Start while it is.)
    bool running() const { return m_phase == QLatin1String("running"); }

    // Re-reads what is installed. Cheap (sizes only); the Test page, Settings and Welcome call it.
    Q_INVOKABLE void refresh();

    // --- the flow ---
    // Starts the install (the Notice's "Download and install", the Welcome card, the check row, Settings).
    Q_INVOKABLE void begin();
    Q_INVOKABLE void cancelSetup();             // "Cancel setup": stops, deletes what it was writing
    Q_INVOKABLE void continueInBackground();    // closes the dialog; the Notice shows the progress
    Q_INVOKABLE void showProgress();            // the Notice's "Show" while it runs in the background
    Q_INVOKABLE void tryAgain();                // after a failure: redoes only what isn't done
    Q_INVOKABLE void closeDialog();             // "Close" (failure) and "Done"
    Q_INVOKABLE void notNow();                  // hides the Notice until the next launch
    Q_INVOKABLE void showHostHelp();            // opens the Linux driver or device-access dialog
    Q_INVOKABLE void closeHostDialog();
    // --- Settings ---
    Q_INVOKABLE void reinstall();               // the same flow, over the existing copy; the models stay
    Q_INVOKABLE void removeRuntime();

    // Tests: the system side, the runtimes' folder, the progress gate.
    void setBackendForTest(Backend backend);
    void setProgressIntervalMs(int ms) { m_progressMs = ms; }
    void waitForIdle();
    // Pictures and QML tests: put the controller in a state without a network or an installer. `scenario`:
    // "missing" | "damaged" | "ready" | "other" | "driver" | "access" | "running" | "background" | "done" | "vc-refused" |
    // "sha-mismatch" | "check-failed". `vendor` picks the words and sizes (the pin comes from the backend).
    // Made-up runtime pins for the pictures and the QML tests (Intel with one archive, Qualcomm with three).
    static QVector<npu::RuntimePin> samplePinsForTest();
    void setScenarioForTest(const QString &scenario, npu::NpuVendor vendor, double doneMb = 412);
    void clearScenarioForTest();

signals:
    void stateChanged();
    void noticeChanged();
    void includeModelsChanged();
    void phaseChanged();
    void progressChanged();
    void hostDialogChanged();
    void lockedChanged();
    // A line for the run log (the failure's details).
    void logLine(const QString &message);
    // The install, models and check finished well.
    void finished();

private:
    struct Step {
        QString id;        // "dl0", "dl1", ... "install", "vc", "models", "check"
        QString label;
        QString value;
        QString state;     // "waiting" | "doing" | "done" | "failed"
        qint64 bytes = 0;  // download steps: the archive's size
    };

    void buildSteps();
    void setStep(const QString &id, const QString &state, const QString &value = {});
    int stepIndex(const QString &id) const;
    void startWorker();
    void onInstallProgress(const npu::InstallProgress &p);
    void onModelsProgress(const npu::FetchProgress &p);
    void onStage(const QString &stage);   // GUI thread: the worker moved on to "install" | "vc" | "models" | "check"
    void onFinished(const npu::InstallResult &r, const npu::FetchResult &models, const QString &checkError, const QString &failedStage);
    void failWith(const QString &stage, const QString &line, const QString &hint, const QString &details, const QString &value);
    void updateRate(qint64 done);
    void setPhase(const QString &phase);
    void setState(const QString &state);
    void joinWorker();
    void lockEverything();
    void unlockEverything();
    npu::NpuVendor vendor() const { return m_vendor; }
    const npu::RuntimePin *pin() const;
    void applyDetect(const npu::NpuDetect &d);

    SettingsStore &m_settings;
    Storage &m_storage;
    StorageController &m_storageController;
    RunController &m_run;
    std::function<SystemSnapshot()> m_snapshot;
    Backend m_backend;

    npu::NpuVendor m_vendor = npu::NpuVendor::Null;
    QString m_deviceName;
    QString m_state = QStringLiteral("none");
    QString m_foundVersion;
    QString m_problemPath;           // "unsafe": the folder, as Windows shows it
    qint64 m_modelsMissingBytes = 0;
    qint64 m_installedBytes = 0;     // what the installed folder really holds (0 = not read)
    bool m_includeModels = true;
    bool m_notNow = false;           // "Not now": until the next launch
    QString m_hostDialog;
    bool m_scenario = false;         // set by setScenarioForTest

    QString m_phase = QStringLiteral("idle");
    bool m_dialogOpen = false;
    bool m_cancelling = false;
    bool m_locked = false;
    QVector<Step> m_steps;
    // What is already done, so Try again redoes only the rest.
    bool m_installDone = false, m_vcDone = false, m_vcNeeded = false, m_modelsDone = false;
    bool m_withModels = false;
    bool m_vcOnly = false;           // the files are installed; only Microsoft's Visual C++ runtime is missing
    bool m_rebootNeeded = false;
    qint64 m_runtimeBytes = 0, m_runtimeDone = 0, m_modelsBytes = 0, m_modelsDoneBytes = 0;
    QString m_rateText;
    QString m_failureLine, m_failureHint, m_failureDetails, m_failureLink, m_failureLinkText, m_failedStage;

    QThread *m_thread = nullptr;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    QElapsedTimer m_gate, m_clock;
    qint64 m_lastDone = 0, m_lastMs = 0;
    double m_speed = 0;
    int m_progressMs = 1000;
};

} // namespace sb
