// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/result.h"
#include "tests/npu/models/pack_fetcher.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QVariantList>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QThread;

namespace sb {

class SettingsStore;
class Storage;
class StorageController;

// QML singleton "NpuPack": the NPU model pack on this PC (Phase 4d §3.3, §3.4, §8).
// It asks before the first download, downloads on a worker thread while RunController
// waits, shows the progress once a second, reports a failure with its reason, and runs
// the Settings rows (check, remove, the download address). RunController decides what
// happens next from the signals; nothing here starts a test.
//
// phase: "idle" | "asking" | "downloading" | "failed".
class NpuPackController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(QString phase READ phase NOTIFY phaseChanged)
    // --- the ask (ZB) ---
    Q_PROPERTY(QString sizeText READ sizeText NOTIFY stateChanged)
    Q_PROPERTY(QString hostText READ hostText NOTIFY stateChanged)
    Q_PROPERTY(QString licensesUrl READ licensesUrl CONSTANT)
    // --- the download (M-D3) ---
    Q_PROPERTY(QString doneText READ doneText NOTIFY progressChanged)
    Q_PROPERTY(QString totalText READ totalText NOTIFY stateChanged)
    Q_PROPERTY(double fraction READ fraction NOTIFY progressChanged)
    Q_PROPERTY(QString speedText READ speedText NOTIFY progressChanged)
    Q_PROPERTY(QString timeLeftText READ timeLeftText NOTIFY progressChanged)
    Q_PROPERTY(QString fileText READ fileText NOTIFY progressChanged)
    Q_PROPERTY(QString sourceText READ sourceText NOTIFY stateChanged)
    Q_PROPERTY(QVariantList models READ models NOTIFY progressChanged)
    // --- the failure (M-D4) ---
    Q_PROPERTY(QString failureTitle READ failureTitle NOTIFY failureChanged)
    Q_PROPERTY(QString failureLine READ failureLine NOTIFY failureChanged)
    Q_PROPERTY(QString failureHint READ failureHint NOTIFY failureChanged)
    Q_PROPERTY(QString failureDetails READ failureDetails NOTIFY failureChanged)
    Q_PROPERTY(bool failureCanRetry READ failureCanRetry NOTIFY failureChanged)
    // --- Settings (M-D5) ---
    // "ready" | "missing" | "checking"
    Q_PROPERTY(QString modelsState READ modelsState NOTIFY stateChanged)
    Q_PROPERTY(QString modelsName READ modelsName NOTIFY stateChanged)
    Q_PROPERTY(QString modelsInfo READ modelsInfo NOTIFY stateChanged)
    Q_PROPERTY(QString modelsMessage READ modelsMessage NOTIFY stateChanged)
    // Something of this pack is on disk (files or a half-done download): Remove is offered.
    Q_PROPERTY(bool canRemove READ canRemove NOTIFY stateChanged)
    Q_PROPERTY(bool checking READ checking NOTIFY lockedChanged)
    Q_PROPERTY(QString address READ address NOTIFY addressChanged)
    Q_PROPERTY(QString addressShown READ addressShown NOTIFY addressChanged)
    Q_PROPERTY(bool locked READ locked NOTIFY lockedChanged)
    Q_PROPERTY(QString lockedReason READ lockedReason NOTIFY lockedChanged)

public:
    // snapshot: this PC's system information (for the NPU's vendor).
    NpuPackController(SettingsStore &settings, Storage &storage, StorageController &storageController,
                      std::function<SystemSnapshot()> snapshot, QObject *parent = nullptr);
    ~NpuPackController() override;

    bool available() const { return m_pack.has_value(); }
    QString phase() const;
    QString sizeText() const;
    QString hostText() const;
    QString licensesUrl() const;
    QString doneText() const;
    QString totalText() const;
    double fraction() const;
    QString speedText() const { return m_speedText; }
    QString timeLeftText() const { return m_timeLeftText; }
    QString fileText() const { return m_fileText; }
    QString sourceText() const;
    QVariantList models() const { return m_rows; }
    QString failureTitle() const { return m_failureTitle; }
    QString failureLine() const { return m_failureLine; }
    QString failureHint() const { return m_failureHint; }
    QString failureDetails() const { return m_failureDetails; }
    bool failureCanRetry() const { return m_failureCanRetry; }
    QString modelsState() const;
    QString modelsName() const;
    QString modelsInfo() const;
    QString modelsMessage() const { return m_message; }
    bool canRemove() const { return m_hasLeftovers; }
    bool checking() const { return m_checking; }
    QString address() const;
    QString addressShown() const;
    bool locked() const;
    QString lockedReason() const;

    // Re-reads the NPU's vendor and the files on disk. Cheap (sizes only); the
    // Settings page and RunController call it before they look.
    Q_INVOKABLE void refresh();
    // True when the picked NPU's models aren't all there (by size; hashing waits for
    // the download and for Check files).
    bool needsModels();
    // What the setup dialog needs to size and plan its models step (Phase 4d §4.3): the picked NPU's vendor,
    // and the bytes of the pack and of what is still missing from it (by size).
    sb::npu::NpuVendor vendor() const { return m_vendor; }
    qint64 packBytes() const { return m_total; }
    qint64 missingBytes() const { return m_missing; }
    const std::optional<sb::npu::Pack> &pack() const { return m_pack; }

    // --- the flow (RunController drives it; the dialogs answer) ---
    void ask();
    Q_INVOKABLE void answerDownload();   // "Download and run", and "Try again"
    Q_INVOKABLE void answerWithout();    // "Run without NPU"
    Q_INVOKABLE void answerCancel();     // Cancel (ask or failure)
    Q_INVOKABLE void cancelDownload();   // "Cancel download"

    // --- Settings ---
    Q_INVOKABLE void checkFiles();
    Q_INVOKABLE void removeModels();
    // Saves the download address; "" = the default. Returns "" or what is wrong with it.
    Q_INVOKABLE QString setAddress(const QString &address);
    Q_INVOKABLE void resetAddress();
    // RunController tells it a run is on (the NPU settings lock until it ends).
    void setRunning(bool running);
    // NpuSetupController tells it the runtime setup is on (the NPU settings lock until it ends).
    void setSetupRunning(bool running);

    // Tests: a fixture pack instead of the vendor's embedded one, and a progress gate.
    void setPackForTest(std::optional<sb::npu::Pack> pack, sb::npu::NpuVendor vendor);
    // Tests: the per-machine folders (where the copies of the models are kept) are under `root`, with the test permission host instead of
    // the system's. "" = the real ones.
    void setMachineRootForTest(const QString &root) { m_machineRoot = root; }
    void setProgressIntervalMs(int ms) { m_progressMs = ms; }
    // Waits for the worker (tests).
    void waitForIdle();
    // Pictures and QML tests: put the controller in a state without a network. `missingFiles` < 0 =
    // what is on disk; `speedMBps` > 0 fills the speed and time-left lines. clearStateForTest() undoes it.
    void setStateForTest(const QString &phase, qint64 doneBytes = 0, int missingFiles = -1, double speedMBps = 0);
    void failForTest(sb::npu::FetchError kind, const QString &detail, int status = 0, const QString &extra = {});
    void clearStateForTest();

signals:
    void phaseChanged();
    void stateChanged();
    void progressChanged();
    void failureChanged();
    void addressChanged();
    void lockedChanged();
    // The models are on this PC (after a download). RunController goes on to start.
    void downloaded();
    // "Run without NPU" (ask or failure): RunController unticks NPU for this run and goes on.
    void withoutNpu();
    // The user backed out (ask, failure or Cancel download): nothing runs.
    void dismissed();
    // A line for the run log (the failure's details).
    void logLine(const QString &message);

private:
    void startDownload();
    void setPhase(const QString &phase);
    void onProgress(const sb::npu::FetchProgress &p);
    void onFinished(const sb::npu::FetchResult &r);
    void fail(const sb::npu::FetchResult &r);
    void buildRows();
    void updateRows(qint64 done);
    void joinWorker();
    void lockData(const QString &reason);
    void unlockData();
    QString dataDir() const;
    QString source() const;

    SettingsStore &m_settings;
    Storage &m_storage;
    StorageController &m_storageController;
    std::function<SystemSnapshot()> m_snapshot;
    std::optional<sb::npu::Pack> m_pack;
    sb::npu::NpuVendor m_vendor = sb::npu::NpuVendor::Null;
    QString m_vendorId;   // the manifest's vendor id ("intel")
    int m_missingFiles = 0;
    bool m_hasLeftovers = false;
    bool m_dataLocked = false;
    int m_forcedMissing = -1;   // tests and pictures
    bool m_packForTest = false;
    QString m_machineRoot;

    QString m_phase = QStringLiteral("idle");
    bool m_running = false;
    bool m_setupRunning = false;
    bool m_checking = false;
    QString m_message;
    QThread *m_thread = nullptr;
    std::shared_ptr<std::atomic<bool>> m_cancel;

    qint64 m_total = 0, m_done = 0, m_missing = 0;
    int m_fileCount = 0, m_fileIndex = 0;
    QVariantList m_rows;
    QString m_speedText, m_timeLeftText, m_fileText;
    QElapsedTimer m_gate, m_clock;
    qint64 m_lastDone = 0, m_lastMs = 0;
    double m_speed = 0;   // bytes per second, smoothed
    int m_progressMs = 1000;

    QString m_failureTitle, m_failureLine, m_failureHint, m_failureDetails;
    bool m_failureCanRetry = true;
};

} // namespace sb
