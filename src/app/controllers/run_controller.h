// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/busy_sources.h"
#include "app/controllers/npu_pack_controller.h"
#include "app/models/live_model.h"
#include "core/busy_monitor.h"
#include "core/orchestrator.h"
#include "core/registry.h"
#include "core/selection_model.h"
#include "storage/sqlite_run_sink.h"

#include <QAbstractItemModel>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QThreadPool>
#include <QTimer>
#include <QVector>
#include <QVariantList>

#include <functional>

#include <cmath>
#include <map>
#include <memory>
#include <optional>

namespace sb {

class AppController;
class LogModel;
class OptionsModel;
class PowerInhibitor;
class RunQueueModel;
class SettingsStore;
class Storage;
class StorageController;

// QML singleton "RunController": the Run screen (picker, option tabs,
// preconditions, estimate, run bar) and the live run behind the Progress
// screen (queue, log, Stop, ETA). Owns the registry, the selection, one
// OptionValues per test and the Orchestrator.
// The smoke run's verdict on one test's result (SYNTHEON_SMOKE, CI): Ok
// passes; so does a RAM result that is Partial only because loaded latency
// is N/A "needs at least two cores" (a one-core runner, §5.4; the release
// build has no hook to share the core). Anything else fails.
bool smokeAccepts(const TestResult &result);

class RunController : public QObject
{
    Q_OBJECT
    // --- Run screen ---
    Q_PROPERTY(QAbstractItemModel *catalog READ catalog CONSTANT)
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY selectionChanged)
    Q_PROPERTY(bool runsAloneSelected READ runsAloneSelected NOTIFY selectionChanged)
    Q_PROPERTY(QString estimateText READ estimateText NOTIFY estimateChanged)
    // "21 min" for the picked tests (empty for none, and for a Battery run, which has no countdown).
    Q_PROPERTY(QString estimateDuration READ estimateDuration NOTIFY estimateChanged)
    Q_PROPERTY(QString runButtonText READ runButtonText NOTIFY selectionChanged)
    Q_PROPERTY(bool canStart READ canStart NOTIFY startabilityChanged)
    Q_PROPERTY(QStringList problems READ problems NOTIFY startabilityChanged)
    // Why the last Start was refused (shown in the run bar); cleared by the next try or edit.
    Q_PROPERTY(QStringList startErrors READ lastStartErrors NOTIFY startErrorsChanged)
    Q_PROPERTY(QVariantList tabs READ tabs NOTIFY selectionChanged)
    Q_PROPERTY(QString activeTab READ activeTab WRITE setActiveTab NOTIFY activeTabChanged)
    Q_PROPERTY(QObject *options READ options NOTIFY activeTabChanged)
    Q_PROPERTY(QVariantList preconditions READ preconditions NOTIFY preconditionsChanged)
    Q_PROPERTY(bool probing READ probing NOTIFY probingChanged)
    // Bumps when a pick (drive, GPU) or the system information changes, so a card re-reads hardwareOf().
    Q_PROPERTY(int hardwareRevision READ hardwareRevision NOTIFY hardwareChanged)
    // The tests waiting for the NPU model download: "This run" on the getting-ready screen.
    Q_PROPERTY(QAbstractItemModel *prepQueue READ prepQueue CONSTANT)
    // --- the busy-PC check (design §11): Start asks through requestStart(); start() never waits ---
    // "" (no dialog), "checking", "busy", "waiting" or "gaveup".
    Q_PROPERTY(QString busyState READ busyState NOTIFY busyChanged)
    // The processor share other programs used, averaged over the last 10 seconds, in percent.
    Q_PROPERTY(int busyPercent READ busyPercent NOTIFY busyChanged)
    // The drive rule (Storage picked, about 100 MB/s from other programs) is what tripped, not the processor.
    Q_PROPERTY(bool busyDisk READ busyDisk NOTIFY busyChanged)
    Q_PROPERTY(int busyDiskMBps READ busyDiskMBps NOTIFY busyChanged)
    // --- the live run ---
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(bool stopping READ stopping NOTIFY runningChanged)
    Q_PROPERTY(bool needsRestart READ needsRestart NOTIFY runningChanged)
    Q_PROPERTY(bool hasRun READ hasRun NOTIFY runChanged)
    Q_PROPERTY(QString runUuid READ runUuid NOTIFY runChanged)
    Q_PROPERTY(QString runTitle READ runTitle NOTIFY runChanged)
    Q_PROPERTY(QString runSubtitle READ runSubtitle NOTIFY etaChanged)
    Q_PROPERTY(QAbstractItemModel *queue READ queue CONSTANT)
    Q_PROPERTY(QAbstractItemModel *log READ log CONSTANT)
    Q_PROPERTY(QString currentStage READ currentStage NOTIFY currentChanged)
    Q_PROPERTY(QString currentTestColor READ currentTestColor NOTIFY currentChanged)
    // The running test's name and its own stage text.
    Q_PROPERTY(QString currentTestName READ currentTestName NOTIFY currentChanged)
    Q_PROPERTY(QString stageText READ stageText NOTIFY currentChanged)
    // "Test 2 of 4" and "step 1 of 3"; a number is 0 before the first one, and
    // stepCount is 0 for a test without sub-tests.
    Q_PROPERTY(int testNumber READ testNumber NOTIFY currentChanged)
    Q_PROPERTY(int testCount READ testCount NOTIFY currentChanged)
    Q_PROPERTY(int stepNumber READ stepNumber NOTIFY currentChanged)
    Q_PROPERTY(int stepCount READ stepCount NOTIFY currentChanged)
    // "15 min left", "45 s left", "Almost done"; empty when nothing runs.
    Q_PROPERTY(QString timeLeftText READ timeLeftText NOTIFY etaChanged)
    Q_PROPERTY(sb::LiveModel *live READ live CONSTANT)
    // The running test's id, for its tile.
    Q_PROPERTY(QString currentTestId READ currentTestId NOTIFY currentChanged)
    // The running test's sub-tests, [{name, state}]: waiting, now, or how it
    // ended: done, partial, error, cancelled, timed_out, interrupted, skipped.
    Q_PROPERTY(QVariantList steps READ steps NOTIFY currentChanged)
    // The step the live chart's latest point was measured in; 0 once that step
    // is over.
    Q_PROPERTY(int chartStep READ chartStep NOTIFY currentChanged)
    // The run's status key ("completed", "stopped", "interrupted"), how many
    // of its tests finished and how long it took.
    Q_PROPERTY(QString runStatus READ runStatus NOTIFY runChanged)
    Q_PROPERTY(int testsDone READ testsDone NOTIFY runChanged)
    Q_PROPERTY(QString runTimeText READ runTimeText NOTIFY runChanged)
    // --- the held interface (Phase 4a P10): while a test draws in its own
    // window (the GPU test) the main window holds still ---
    Q_PROPERTY(bool interfaceHeld READ interfaceHeld NOTIFY interfaceHeldChanged)
    // M8: the live part on the held card ("Shading · DirectX 12"), set when a
    // held progress update's part differs from the last one. A part never repeats
    // the test's name: "Geometry · Vulkan" (the pill adds "GPU · ").
    Q_PROPERTY(QString heldPart READ heldPart NOTIFY heldPartChanged)
    // The held test's name ("GPU"), for the card's title; set before interfaceHeldChanged.
    Q_PROPERTY(QString heldTestName READ heldTestName NOTIFY interfaceHeldChanged)

public:
    RunController(SettingsStore &settings, Storage &storage, StorageController &storageController, AppController &app,
                  Orchestrator::Config config = {}, QObject *parent = nullptr);
    ~RunController() override;

    QAbstractItemModel *catalog() { return &m_selection; }
    SelectionModel &selection() { return m_selection; }
    Registry &registry() { return m_registry; }
    Orchestrator &orchestrator() { return m_orchestrator; }
    int selectedCount() const { return m_selection.selectedCount(); }
    bool runsAloneSelected() const { return m_selection.runsAloneSelected(); }
    QString estimateText() const;
    QString estimateDuration() const;
    // "45 s", "4 min 30 s", "1 h 05 min" (the ETA's and the estimates' wording).
    static QString durationText(qint64 secs);
    QString runButtonText() const;
    bool canStart() const;
    QStringList problems() const;
    QVariantList tabs() const;
    QString activeTab() const { return m_activeTab; }
    void setActiveTab(const QString &id);
    QObject *options();
    QVariantList preconditions() const;
    bool probing() const { return m_probesPending > 0; }
    int hardwareRevision() const { return m_hardwareRevision; }
    QString busyState() const;
    int busyPercent() const { return int(std::lround(m_busyShown.cpuPercent)); }
    bool busyDisk() const { return m_busyShown.diskBusy && !m_busyShown.cpuBusy; }
    int busyDiskMBps() const { return int(std::lround(m_busyShown.diskMBps)); }

    bool running() const;
    bool stopping() const { return m_orchestrator.state() == Orchestrator::State::Stopping; }
    bool needsRestart() const { return m_orchestrator.state() == Orchestrator::State::Abandoned; }
    bool hasRun() const { return !m_orchestrator.currentRun().uuid.isNull(); }
    QString runUuid() const;
    QString runTitle() const;
    QString runSubtitle() const;
    QAbstractItemModel *queue();
    QAbstractItemModel *prepQueue();
    // The NPU model pack: the ask, the download, the Settings rows (a QML singleton of its own).
    NpuPackController &npuPack() { return m_npuPack; }
    // NpuSetupController: the NPU's runtime is being installed. Start is refused until it ends (Phase 4d §4.3).
    void setSetupBusy(bool busy, const QString &reason);
    // A line in the run log for a test's own account (the NPU setup's failure details).
    void appendLog(const QString &testId, const QString &message);
    QAbstractItemModel *log();
    QString currentStage() const { return m_stage; }
    QString currentTestColor() const { return m_stageColor; }
    QString currentTestName() const { return m_currentName; }
    QString stageText() const { return m_stageText; }
    int testNumber() const { return m_testNumber; }
    int testCount() const { return int(m_plannedIds.size()); }
    // The tests the run in progress (or the last one) was started with, in order.
    QStringList plannedIds() const { return m_plannedIds; }
    // True for a placeholder (AI inference, Battery) whose numbers are made up.
    bool isPlaceholder(const QString &testId) const;
    int stepNumber() const { return std::min(m_step, m_stepCount); }
    int stepCount() const { return m_stepCount; }
    QString timeLeftText() const { return m_etaText; }
    // The words for `secs` seconds of estimate left.
    static QString timeLeftWords(double secs);
    LiveModel *live() { return m_live.get(); }
    QString currentTestId() const { return m_currentId; }
    QVariantList steps() const;
    int chartStep() const;
    QString runStatus() const;
    int testsDone() const;
    QString runTimeText() const;
    // Puts what arrived since the last tick on the screen (progress, live
    // values, log lines, the step). The 1 s tick calls it; tests call it too.
    // Does nothing while the interface is held. True if the queue row moved.
    bool flushLive();
    bool interfaceHeld() const { return m_held; }
    QString heldPart() const { return m_heldPart; }
    QString heldTestName() const { return m_heldTestName; }
    // True only with the dev hook SYNTHEON_GPU_MINIMIZE_MAIN=1: the Progress
    // screen then minimises the main window while the interface is held.
    Q_INVOKABLE bool minimizeOnHold() const;

    // The in-progress or last run, for "View results so far".
    const RunRecord &currentRun() const { return m_orchestrator.currentRun(); }
    // The values one test would run with (tests, smoke runs).
    OptionValues valuesFor(const QString &testId);
    // Names for the log and the results (the registry's).
    QString testName(const QString &testId) const;
    QString testColor(const QString &testId) const;

    Q_INVOKABLE void toggle(const QString &testId);
    Q_INVOKABLE void selectAll();
    Q_INVOKABLE void clearSelection();
    // Starts at once. The unattended, smoke and command-line paths call this one, so they never
    // wait or ask. It records the processor load if the monitor has a reading.
    Q_INVOKABLE bool start();
    // What the Start button calls: starts at once on a quiet PC, or when the load can't be read;
    // Before the busy check, if the NPU is picked and its models aren't on this PC, it asks (NpuPack
    // phase "asking") and downloads first; the rest follows when that finishes. start() never does.
    // otherwise opens the busy dialog (busyState) and waits for busyWait / busyRunAnyway / busyCancel.
    Q_INVOKABLE void requestStart();
    Q_INVOKABLE void busyWait();
    Q_INVOKABLE void busyKeepWaiting();
    Q_INVOKABLE void busyRunAnyway();
    Q_INVOKABLE void busyCancel();
    // The Test page is showing: read the machine once a second so Start usually has an answer ready.
    Q_INVOKABLE void setBusyWatching(bool watching);
    // One second's reading (the timer calls it; tests call it with their own readings and clock).
    void busyTick();
    // For the tests: made-up readings and a made-up clock instead of the machine.
    void setBusySamplerForTest(std::function<BusySample()> sampler, std::function<double()> nowSec);
    const BusyMonitor &busyMonitor() const { return m_busyMonitor; }
    Q_INVOKABLE void stop();
    Q_INVOKABLE void refreshProbes();
    Q_INVOKABLE void setOption(const QString &testId, const QString &key, const QVariant &value);
    // The first-run "hardware check": one row per test from its probe:
    // {id, name, colorToken, state: good|partial|na, detail, hint}.
    QVariantList hardwareCheck() const;
    // One test's line of the hardware check: its state (good|partial|na), the detail text and the word the Welcome window says.
    struct HardwareRow {
        QString state, detail, word;
    };
    static HardwareRow hardwareRow(const Availability &availability, bool probed);
    QString scratchRoot() const { return m_scratchRoot; }

    Q_INVOKABLE QStringList lastStartErrors() const { return m_startErrors; }
    // "~24 s" / "~2 min" for a picker row, from the test's own estimate.
    Q_INVOKABLE QString estimateOf(const QString &testId);
    // The card's hardware line for this PC and the part picked in Options ("1 TB NVMe"); empty if not known.
    Q_INVOKABLE QString hardwareOf(const QString &testId) const;

    // SYNTHEON_SMOKE=1 (§10): runs every available stub, then Battery with
    // its preconditions overridden, and exits 0 if all of it worked.
    void runSmoke();

signals:
    void busyChanged();
    void hardwareChanged();
    void selectionChanged();
    void estimateChanged();
    void startabilityChanged();
    void activeTabChanged();
    void preconditionsChanged();
    void probingChanged();
    void runningChanged();
    void runChanged();
    void etaChanged();
    void currentChanged();
    void runStarted();
    void runFinished(const QString &uuid, const QString &status);
    void startRefused(const QStringList &errors);
    void startErrorsChanged();
    void runUpdated();  // a test finished: the current run changed
    void interfaceHeldChanged();
    void heldPartChanged();

private:
    struct TestState {
        Availability availability;
        bool probed = false;
        OptionValues values;
        std::unique_ptr<OptionsModel> model;
    };

    TestState *stateOf(const QString &id) const;
    void onSelectionChanged();
    void onProbeResult(const QString &id, const Availability &availability, const OptionSchema &schema);
    void updatePreconditions();
    OptionSchema effectiveSchema(const QString &id) const;
    void updateRunning();
    void refreshEta();
    // Stops/starts m_ticker; on release applies what was buffered and emits
    // etaChanged().
    // `replayProgress` false drops the buffered progress instead (a test that is
    // already finished: its row must keep its final text).
    void setHeld(bool held, bool replayProgress = true);
    void applyProgress(const ProgressUpdate &u);
    void connectOrchestrator();
    std::unique_ptr<ProbeContext> makeProbeContext() const;
    QStringList validationErrors() const;
    bool startRun(bool recordBusy);
    void continueRequestStart();
    void restoreNpuTick();
    void onNpuPhaseChanged();
    void applyBusyOutcome(BusyGate::Outcome outcome);
    double busyNowSec() const;
    QString busyDriveMount() const;

    Storage &m_storage;
    StorageController &m_storageController;
    AppController &m_app;
    SettingsStore &m_settings;
    // Before m_orchestrator: it is copied from the config that m_orchestrator's
    // initialiser then moves from.
    QString m_scratchRoot;
    Registry m_registry;
    SelectionModel m_selection;
    SqliteRunSink m_sink;
    std::unique_ptr<PowerInhibitor> m_inhibitor;
    Orchestrator m_orchestrator;
    std::unique_ptr<RunQueueModel> m_queue;
    std::unique_ptr<RunQueueModel> m_prepQueue;
    NpuPackController m_npuPack;
    bool m_setupBusy = false;
    QString m_setupReason;
    bool m_npuUnticked = false;   // "Run without NPU": the tick comes back when that run is over
    std::unique_ptr<LogModel> m_log;
    std::map<QString, std::unique_ptr<TestState>> m_state;
    QStringList m_previousSelection;
    QString m_activeTab;
    QVariantList m_preconditions;
    bool m_preconditionsBlocking = false;
    int m_probesPending = 0;
    int m_hardwareRevision = 0;
    BusyMonitor m_busyMonitor;
    BusyGate m_busyGate{m_busyMonitor};
    BusySources m_busySources;
    QTimer m_busyTimer;
    QElapsedTimer m_busyClock;
    BusyReading m_busyShown;
    bool m_busyWatching = false;
    std::function<BusySample()> m_busySampler;
    std::function<double()> m_busyNow;
    QTimer m_ticker;
    QString m_stage, m_stageColor;
    QDateTime m_runStarted;
    QStringList m_plannedIds;
    QHash<QString, double> m_estimateByTest;
    double m_actualMs = 0, m_estimatedMs = 0;
    QStringList m_finishedIds;
    QString m_currentId;            // the test running now (for the live ETA)
    QElapsedTimer m_currentClock;   // since it started
    QString m_etaText;
    QStringList m_startErrors;
    QThreadPool m_probePool;  // this controller's probe tasks only
    bool m_smoke = false;
    bool m_smokeBatteryStarted = false;
    // What arrived since the screen last changed: applied by flushLive(), so
    // once a second, or on release for the held interface.
    std::optional<ProgressUpdate> m_pendingProgress;
    QVector<LogLine> m_pendingLog;
    QVector<LiveValue> m_pendingLive;
    int m_pendingSteps = 0;  // sub-tests begun in the current test
    std::unique_ptr<LiveModel> m_live;
    QString m_currentName, m_stageText;
    int m_testNumber = 0, m_step = 0, m_stepCount = 0;
    QHash<QString, QVector<std::pair<QString, QString>>> m_stepsByTest;  // id and name, as planned at the start
    QStringList m_pendingBegun, m_begun;  // the current test's sub-tests begun so far
    QHash<QString, Status> m_pendingEnded, m_ended;  // and how those that ended did
    // The step (its number and id) the newest chart point arrived in.
    std::pair<int, QString> m_pendingChartStep, m_chartStep;
    bool m_held = false;
    QString m_heldPart, m_heldTestName;
    int m_heldIndex = -1;
};

} // namespace sb
