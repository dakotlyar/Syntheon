// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/controllers/run_controller.h"
#include "app/models/plain_names.h"
#include "core/units.h"
#include "sysinfo/hardware_text.h"

#include "app/controllers/app_controller.h"
#include "app/controllers/storage_controller.h"
#include "app/models/log_model.h"
#include "app/models/options_model.h"
#include "app/models/run_queue_model.h"
#include "core/power_inhibitor.h"
#include "storage/settings_store.h"
#include "storage/storage.h"
#include "tests/builtin_tests.h"

#include "syntheon_version.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QThreadPool>

#include <algorithm>
#include <cmath>
#include <utility>

Q_LOGGING_CATEGORY(lcRun, "syntheon.run")

namespace sb {

namespace {

class AppProbeContext : public ProbeContext
{
public:
    AppProbeContext(SystemSnapshot s, PrivilegedOps &ops, QString npuPackSource, QString npuCacheRoot)
        : m_system(std::move(s)),
          m_ops(ops),
          m_npuPackSource(std::move(npuPackSource)),
          m_npuCacheRoot(std::move(npuCacheRoot))
    {
    }
    const SystemSnapshot &system() const override { return m_system; }
    PrivilegedOps &privileged() const override { return m_ops; }
    QString npuPackSource() const override { return m_npuPackSource; }
    QString npuCacheRoot() const override { return m_npuCacheRoot; }

private:
    SystemSnapshot m_system;
    PrivilegedOps &m_ops;
    // Snapshot the Settings/Storage-backed NPU values by value on the UI thread:
    // QSettings (SettingsStore) and Storage are reentrant-not-threadsafe, and
    // refreshProbes() builds this context on worker threads — reading them here
    // would cross threads. The SnapshotProbeContext pattern.
    QString m_npuPackSource;
    QString m_npuCacheRoot;
};

QString preconditionState(Precondition::State s)
{
    switch (s) {
    case Precondition::State::Met: return QStringLiteral("met");
    case Precondition::State::NotMet: return QStringLiteral("notmet");
    case Precondition::State::WillApplyAtStart: return QStringLiteral("apply");
    }
    return {};
}

Orchestrator::Config withPrivileged(Orchestrator::Config c, AppController &app)
{
    // The orchestrator always gets a privileged backend; without one
    // tests would get an Unavailable stand-in silently.
    c.privileged = &app.privileged();
    Q_ASSERT(c.privileged);
    return c;
}

Registry &populated(Registry &r)
{
    registerBuiltinTests(r);
    return r;
}

} // namespace

RunController::RunController(SettingsStore &settings, Storage &storage, StorageController &storageController, AppController &app,
                             Orchestrator::Config config, QObject *parent)
    : QObject(parent),
      m_storage(storage),
      m_storageController(storageController),
      m_app(app),
      m_settings(settings),
      m_scratchRoot(config.scratchRoot),
      m_selection(populated(m_registry)),
      m_sink([this] { return m_storage.dbPath(); }),
      m_inhibitor(createSystemPowerInhibitor()),
      m_orchestrator(m_registry, m_sink, *m_inhibitor, withPrivileged(std::move(config), app)),
      m_queue(std::make_unique<RunQueueModel>()),
      m_prepQueue(std::make_unique<RunQueueModel>()),
      m_npuPack(settings, storage, storageController, [this] { return m_app.snapshotForRun(); }),
      m_log(std::make_unique<LogModel>(5000)),
      m_live(std::make_unique<LiveModel>())
{
    m_log->setNameResolver([this](const QString &id) { return testName(id); });
    m_log->setColorResolver([this](const QString &id) { return testColor(id); });
    for (const auto &t : m_registry.tests())
        m_state.emplace(t->info().id, std::make_unique<TestState>());

    connect(&m_selection, &SelectionModel::selectionChanged, this, &RunController::onSelectionChanged);
    connectOrchestrator();

    // The NPU model download (Phase 4d §8.1): asked before the busy check, run before any test.
    connect(&m_npuPack, &NpuPackController::phaseChanged, this, &RunController::onNpuPhaseChanged);
    connect(&m_npuPack, &NpuPackController::lockedChanged, this, &RunController::startabilityChanged);
    connect(&m_npuPack, &NpuPackController::downloaded, this, &RunController::continueRequestStart);
    connect(&m_npuPack, &NpuPackController::withoutNpu, this, [this] {
        m_npuUnticked = m_selection.isSelected(QStringLiteral("npu"));
        if (m_npuUnticked)
            m_selection.setSelected(QStringLiteral("npu"), false);
        if (m_selection.selectedCount() == 0) {
            restoreNpuTick();
            m_startErrors = {tr("The NPU test was the only one picked. Pick another test, or download the NPU models.")};
            emit startErrorsChanged();
            emit startRefused(m_startErrors);
            m_app.setSection(QStringLiteral("run"));
            return;
        }
        continueRequestStart();
    });
    connect(&m_npuPack, &NpuPackController::dismissed, this, [this] { m_app.setSection(QStringLiteral("run")); });
    connect(&m_npuPack, &NpuPackController::logLine, this, [this](const QString &message) {
        LogLine line;
        line.timestamp = QDateTime::currentDateTime();
        line.level = LogLevel::Error;
        line.testId = QStringLiteral("npu");
        line.message = message;
        m_log->append(line);
    });
    connect(this, &RunController::runFinished, this, [this] { restoreNpuTick(); });

    // The one tick a second: what a run reported since the last one, the elapsed
    // times, the ETA and the polled preconditions.
    m_ticker.setInterval(1000);
    connect(&m_ticker, &QTimer::timeout, this, [this] {
        if (!flushLive())
            m_queue->tick();
        refreshEta();
        updatePreconditions();
    });
    m_ticker.start();

    // The snapshot (and the power state) arrives after startup: probe again.
    connect(&m_app, &AppController::systemInfoChanged, this, [this] {
        ++m_hardwareRevision;
        emit hardwareChanged();
        if (m_app.systemInfoReady() && !m_smoke)
            refreshProbes();
    });
    connect(&m_app, &AppController::powerChanged, this, &RunController::updatePreconditions);
    // Start is offered only once probing and startup recovery are done.
    connect(this, &RunController::probingChanged, this, &RunController::startabilityChanged);
    connect(&m_storageController, &StorageController::lockedChanged, this, &RunController::startabilityChanged);
    // The privileged helper dying mid-run stops the run (saved as
    // Stopped, D3); the Retry / Quit dialog (D1) then blocks the window.
    connect(&m_app, &AppController::authChanged, this, [this] {
        if (m_app.authStateName() == QLatin1StringView("failed") && running()) {
            qCWarning(lcRun) << "the privileged helper stopped during a run; stopping the run";
            m_orchestrator.stop();
        }
    });
}

RunController::~RunController()
{
    // Probe tasks hold `this`, the registry and the privileged ops; let them
    // finish before any of those go away (their results are dropped with the
    // object's queued events). A probe may be blocked in a privileged request
    // (up to its 15 s timeout): fail those first, and wait only for our own
    // pool, so quitting never freezes the window.
    m_app.abortPrivileged();
    m_probePool.waitForDone();
    // ~Orchestrator stops a run that is still on and says so; by then the
    // models those handlers fill are destroyed.
    m_orchestrator.disconnect(this);
}

RunController::TestState *RunController::stateOf(const QString &id) const
{
    const auto it = m_state.find(id);
    return it == m_state.end() ? nullptr : it->second.get();
}

// ---------------------------------------------------------------- orchestrator

void RunController::connectOrchestrator()
{
    qRegisterMetaType<RunRecord>();
    qRegisterMetaType<TestResult>();
    qRegisterMetaType<ProgressUpdate>();
    qRegisterMetaType<LogLine>();
    qRegisterMetaType<LiveValue>();

    connect(&m_orchestrator, &Orchestrator::runStarted, this, [this](const RunRecord &, const QStringList &ids) {
        m_plannedIds = ids;
        m_finishedIds.clear();
        m_actualMs = m_estimatedMs = 0;
        m_currentId.clear();
        m_currentClock.invalidate();
        m_runStarted = QDateTime::currentDateTime();
        m_estimateByTest.clear();
        QVector<RunQueueModel::Planned> plan;
        m_stepsByTest.clear();
        for (const QString &id : ids) {
            plan.append({id, testName(id), testColor(id)});
            const ITest *test = m_registry.find(id);
            const OptionValues values = valuesFor(id);
            m_estimateByTest.insert(id, double(test->estimate(values).count()));
            // The sub-tests that will run: the fixed ones and the ticked ones.
            const QStringList ticked = values.value(kSubTestsOptionKey).toStringList();
            QVector<std::pair<QString, QString>> steps;
            for (const SubTestInfo &sub : test->info().subTests) {
                if (!sub.userSelectable || ticked.contains(sub.id))
                    steps.append({sub.id, sub.name});
            }
            m_stepsByTest.insert(id, steps);
        }
        m_queue->setPlan(plan);
        m_log->clear();
        m_pendingProgress.reset();
        m_pendingLog.clear();
        m_pendingLive.clear();
        m_pendingSteps = m_step = m_stepCount = m_testNumber = 0;
        m_pendingBegun.clear();
        m_begun.clear();
        m_pendingEnded.clear();
        m_ended.clear();
        m_pendingChartStep = m_chartStep = {};
        m_currentName.clear();
        m_stageText.clear();
        m_live->clear();
        m_stage.clear();
        m_storageController.setLocked(true, tr("A run is in progress."));
        refreshEta();
        emit runChanged();
        emit runStarted();
    });
    connect(&m_orchestrator, &Orchestrator::stateChanged, this, [this](Orchestrator::State state) {
        if (state == Orchestrator::State::Stopping)
            flushLive();
        updateRunning();
    });
    connect(&m_orchestrator, &Orchestrator::testStarted, this, [this](int index, const QString &id) {
        flushLive();
        m_pendingSteps = m_step = 0;
        m_pendingBegun.clear();
        m_begun.clear();
        m_pendingEnded.clear();
        m_ended.clear();
        m_pendingChartStep = m_chartStep = {};
        m_stepCount = int(m_stepsByTest.value(id).size());
        m_testNumber = index + 1;
        m_currentName = testName(id);
        m_stageText.clear();
        m_live->clear(testColor(id));
        m_queue->testStarted(index);
        m_currentId = id;
        m_currentClock.start();
        m_stage = testName(id);
        m_stageColor = testColor(id);
        emit currentChanged();
    });
    connect(&m_orchestrator, &Orchestrator::interfaceHold, this, [this](int index, bool hold) {
        if (hold) {
            m_heldIndex = index;
            m_heldTestName = testName(m_plannedIds.value(index, m_currentId));
        }
        setHeld(hold);
    });
    connect(&m_orchestrator, &Orchestrator::subTestChanged, this, [this](int, const QString &subId, bool finished, Status status) {
        if (finished) {
            m_pendingEnded.insert(subId, status);
        } else {
            ++m_pendingSteps;
            m_pendingBegun.append(subId);
        }
    });
    connect(&m_orchestrator, &Orchestrator::liveValue, this,
            [this](int, const LiveValue &v) {
                m_pendingLive.append(v);
                if (v.x)
                    m_pendingChartStep = {m_pendingSteps, m_pendingBegun.value(m_pendingBegun.size() - 1)};
            });
    connect(&m_orchestrator, &Orchestrator::progress, this, [this](const ProgressUpdate &u) {
        // Only kept: flushLive() puts the newest one on the screen.
        m_pendingProgress = u;
        if (!m_held || u.part == m_heldPart)
            return;
        // Held: only the part reaches the screen (M8). DEF-4: once per part, with the "Now:" line,
        // the queue row's fraction and elapsed time and the ETA move to now. Nothing ticks or
        // animates between parts.
        m_heldPart = u.part;
        if (m_heldIndex >= 0 && m_heldIndex < m_queue->rowCount())
            m_queue->progress({m_heldIndex, u.testId, u.fraction, QStringLiteral("Running in its own window"), {}});
        m_queue->tick();
        refreshEta();
        emit heldPartChanged();
    });
    connect(&m_orchestrator, &Orchestrator::logLine, this, [this](const LogLine &l) {
        // The newest lines, up to what the log keeps (a long hold can't grow without bound).
        if (m_pendingLog.size() >= m_log->capacity())
            m_pendingLog.removeFirst();
        m_pendingLog.append(l);
    });
    connect(&m_orchestrator, &Orchestrator::testFinished, this, [this](int index, const TestResult &r) {
        // A test that is over lets go first, dropping its held progress: replaying
        // it later would overwrite the row's final text (a hung test's reason).
        setHeld(false, false);
        flushLive();
        m_queue->testFinished(index, r);
        if (r.status != Status::NotRun) {
            m_finishedIds.append(r.testId);
            const double est = m_estimateByTest.value(r.testId);
            if (est > 0) {
                m_actualMs += double(r.durationMs);
                m_estimatedMs += est * 1000.0;
            }
        }
        refreshEta();
        emit runUpdated();
    });
    connect(&m_orchestrator, &Orchestrator::runFinished, this, [this](const RunRecord &run) {
        setHeld(false);  // an abandoned run can't post its release
        flushLive();
        // A run abandoned after a hung test leaves the storage locked until
        // restart; a normal finish unlocks it.
        if (m_orchestrator.state() != Orchestrator::State::Abandoned)
            m_storageController.setLocked(false);
        else
            m_storageController.setLocked(true, tr("A test stopped responding. Restart Syntheon first."));
        m_stage.clear();
        m_stageText.clear();
        m_etaText.clear();
        emit currentChanged();
        emit etaChanged();
        emit runChanged();
        m_storageController.historyChanged();
        updatePreconditions();  // paused while the run was on
        emit runFinished(run.uuid.toString(QUuid::WithoutBraces), toKey(run.status));
    });
    connect(&m_orchestrator, &Orchestrator::storageError, this,
            [](const QString &message) { qCWarning(lcRun) << "history write failed:" << message; });
}

void RunController::applyProgress(const ProgressUpdate &u)
{
    m_queue->progress(u);
    // The pill: the test's part when it reports one ("RAM · All-thread
    // bandwidth"), else its stage; the queue row keeps the stage.
    m_stage = QStringLiteral("%1 · %2").arg(testName(u.testId), u.part.isEmpty() ? u.stage : u.part);
    m_stageText = u.stage;
}

bool RunController::flushLive()
{
    if (m_held)
        return false;
    // In arrival order: the log, the live values, then the last progress.
    const QVector<LogLine> lines = std::exchange(m_pendingLog, {});
    for (const LogLine &l : lines)
        m_log->append(l);
    const QVector<LiveValue> values = std::exchange(m_pendingLive, {});
    if (!values.isEmpty())
        m_live->apply(values);
    const QString stage = m_stage, stageText = m_stageText;
    const int step = m_step, chartStepBefore = chartStep();
    const bool ended = m_ended != m_pendingEnded;
    m_ended = m_pendingEnded;
    m_chartStep = m_pendingChartStep;
    m_step = m_pendingSteps;
    m_begun = m_pendingBegun;
    const std::optional<ProgressUpdate> progress = std::exchange(m_pendingProgress, std::nullopt);
    if (progress)
        applyProgress(*progress);
    if (stage != m_stage || stageText != m_stageText || step != m_step || ended || chartStepBefore != chartStep())
        emit currentChanged();
    return progress.has_value();
}

void RunController::setHeld(bool held, bool replayProgress)
{
    if (held == m_held)
        return;
    if (held) {
        flushLive();  // the screen is up to date as it stops
        m_held = true;
        m_ticker.stop();
        // The queue row says where the test is (the mockup: "Running in its own window"),
        // keeping the fraction it has.
        if (m_heldIndex >= 0 && m_heldIndex < m_queue->rowCount()) {
            const double fraction = m_queue->data(m_queue->index(m_heldIndex), RunQueueModel::FractionRole).toDouble();
            m_queue->progress({m_heldIndex, m_plannedIds.value(m_heldIndex), fraction, QStringLiteral("Running in its own window"), {}});
        }
        // The log's pill reads the test's name alone while held (the mockup: "GPU"); the queue row and the card say the rest.
        if (!m_heldTestName.isEmpty() && m_stage != m_heldTestName) {
            m_stage = m_heldTestName;
            emit currentChanged();
        }
    } else {
        m_held = false;
        if (!replayProgress)
            m_pendingProgress.reset();
        flushLive();
        if (!m_heldPart.isEmpty()) {
            m_heldPart.clear();
            emit heldPartChanged();
        }
        m_heldIndex = -1;
        m_ticker.start();
        m_queue->tick();  // the elapsed time and the ETA catch up at once
        refreshEta();
        emit etaChanged();
    }
    emit interfaceHeldChanged();
}

bool RunController::minimizeOnHold() const
{
#if defined(SYNTHEON_DEV_HOOKS)
    return qEnvironmentVariable("SYNTHEON_GPU_MINIMIZE_MAIN") == QLatin1StringView("1");
#else
    return false;
#endif
}

void RunController::updateRunning()
{
    m_npuPack.setRunning(running());
    emit runningChanged();
    emit startabilityChanged();
}

bool RunController::running() const
{
    const auto s = m_orchestrator.state();
    return s == Orchestrator::State::Running || s == Orchestrator::State::Stopping;
}

QString RunController::runUuid() const
{
    return m_orchestrator.currentRun().uuid.toString(QUuid::WithoutBraces);
}

QString RunController::runTitle() const
{
    const int n = int(m_plannedIds.size());
    if (n == 1)
        return running() ? tr("Running %1").arg(testName(m_plannedIds.first())) : tr("Run of %1").arg(testName(m_plannedIds.first()));
    return running() ? tr("Running %n tests", nullptr, n) : tr("Run of %n tests", nullptr, n);
}

QString RunController::runSubtitle() const
{
    if (!m_runStarted.isValid())
        return {};
    QString s = tr("Started %1").arg(m_runStarted.toString(QStringLiteral("HH:mm")));
    if (!m_etaText.isEmpty())
        s += QStringLiteral(" · ") + m_etaText;
    return s;
}

static QString stepState(Status status)
{
    switch (status) {
    case Status::Ok: return QStringLiteral("done");
    case Status::Partial: return QStringLiteral("partial");
    case Status::Error: return QStringLiteral("error");
    case Status::Cancelled: return QStringLiteral("cancelled");
    case Status::TimedOut: return QStringLiteral("timed_out");
    case Status::Interrupted: return QStringLiteral("interrupted");
    case Status::NotAvailable:
    case Status::NotRun: break;
    }
    return QStringLiteral("skipped");
}

int RunController::chartStep() const
{
    const auto &[number, id] = m_chartStep;
    const bool over = m_ended.contains(id) || number != m_step;
    return over ? 0 : std::min(number, m_stepCount);
}

QVariantList RunController::steps() const
{
    QVariantList out;
    for (const auto &[id, name] : m_stepsByTest.value(m_currentId)) {
        const QString state = m_ended.contains(id)   ? stepState(m_ended.value(id))
                              : m_begun.contains(id) ? QStringLiteral("now")
                                                     : QStringLiteral("waiting");
        const PlainName plain = plainMeasurementName(name);
        out.append(QVariantMap{{QStringLiteral("name"), plain.plain},
                               {QStringLiteral("technical"), plain.technical},
                               {QStringLiteral("state"), state}});
    }
    return out;
}

QString RunController::runStatus() const
{
    return hasRun() ? toKey(m_orchestrator.currentRun().status) : QString();
}

int RunController::testsDone() const
{
    const auto &tests = m_orchestrator.currentRun().tests;
    return int(std::count_if(tests.begin(), tests.end(), [](const TestResult &t) {
        return t.status == Status::Ok || t.status == Status::Partial;
    }));
}

QString RunController::runTimeText() const
{
    const RunRecord &run = m_orchestrator.currentRun();
    if (!run.startedAt.isValid() || !run.finishedAt.isValid())
        return {};
    return durationText(run.startedAt.secsTo(run.finishedAt));
}

QAbstractItemModel *RunController::prepQueue()
{
    return m_prepQueue.get();
}

QAbstractItemModel *RunController::queue()
{
    return m_queue.get();
}

QAbstractItemModel *RunController::log()
{
    return m_log.get();
}

namespace sbdetail {

// "45 s", "4 min 30 s", "5 min", "1 h 05 min": seconds below 90 s; then
// minutes and the seconds to the nearest 10 (as the CPU test's log says
// "about 4 min 30 s"); from an hour, hours and the minutes to the nearest
// minute.
QString durationText(qint64 secs)
{
    if (secs < 90)
        return QCoreApplication::translate("RunController", "%1 s").arg(std::max<qint64>(secs, 1));
    if (secs >= 3600 - 30) {
        const qint64 totalMinutes = (secs + 30) / 60;
        return QCoreApplication::translate("RunController", "%1 h %2 min")
            .arg(totalMinutes / 60)
            .arg(totalMinutes % 60, 2, 10, QLatin1Char('0'));
    }
    qint64 m = secs / 60, s = (secs % 60 + 5) / 10 * 10;
    if (s == 60) {
        ++m;
        s = 0;
    }
    return s == 0 ? QCoreApplication::translate("RunController", "%1 min").arg(m)
                  : QCoreApplication::translate("RunController", "%1 min %2 s").arg(m).arg(s);
}

} // namespace sbdetail

QString RunController::durationText(qint64 secs)
{
    return sbdetail::durationText(secs);
}

QString RunController::timeLeftWords(double secs)
{
    // The estimate can run out on a slow drive: never "1 s left" for minutes.
    if (secs <= 1)
        return tr("Almost done");
    qint64 s = qint64(std::ceil(secs));
    if (s >= 90)
        s = (s + 59) / 60 * 60;  // up to whole minutes
    return tr("%1 left").arg(sbdetail::durationText(s));
}

void RunController::refreshEta()
{
    QString text;
    if (running() && !m_plannedIds.isEmpty()) {
        const bool alone = m_registry.find(m_plannedIds.first())
                           && m_registry.find(m_plannedIds.first())->info().exclusivity == Exclusivity::RunsAlone;
        if (alone) {
            text = tr("Running until the battery is empty");
        } else {
            // Corrected by how long the finished tests really took vs their estimates.
            const double ratio = m_estimatedMs > 0 ? m_actualMs / m_estimatedMs : 1.0;
            double remaining = 0;
            for (const QString &id : std::as_const(m_plannedIds)) {
                if (m_finishedIds.contains(id))
                    continue;
                double left = m_estimateByTest.value(id) * ratio;
                // The test running now: its estimate less the time it has run
                // (a live countdown, not a jump at each test's end).
                if (id == m_currentId && m_currentClock.isValid())
                    left = std::max(0.0, left - double(m_currentClock.elapsed()) / 1000.0);
                remaining += left;
            }
            text = timeLeftWords(remaining);
        }
    }
    if (text != m_etaText) {
        m_etaText = text;
        emit etaChanged();
    }
}

bool RunController::isPlaceholder(const QString &testId) const
{
    const ITest *t = m_registry.find(testId);
    return t && t->info().comingLater && t->info().testVersion == 0;
}

QString RunController::testName(const QString &id) const
{
    const ITest *t = m_registry.find(id);
    return t ? t->info().name : id;
}

QString RunController::testColor(const QString &id) const
{
    const ITest *t = m_registry.find(id);
    return t ? t->info().colorToken : QString();
}

// ---------------------------------------------------------------- probing

std::unique_ptr<ProbeContext> RunController::makeProbeContext() const
{
    return std::make_unique<AppProbeContext>(m_app.snapshotForRun(), m_app.privileged(), m_settings.npuPackSource(),
                                             m_storage.dataDir());
}

OptionSchema RunController::effectiveSchema(const QString &id) const
{
    const ITest *t = m_registry.find(id);
    if (!t)
        return {};
    const auto ctx = makeProbeContext();
    return effectiveOptionSchema(*t, *ctx, stateOf(id)->availability);
}

void RunController::refreshProbes()
{
    for (const auto &t : m_registry.tests()) {
        const QString id = t->info().id;
        ++m_probesPending;
        auto snapshot = m_app.snapshotForRun();
        PrivilegedOps *ops = &m_app.privileged();
        ITest *test = t.get();
        // Snapshot the Settings/Storage-backed NPU values on the UI thread; the
        // worker reads only the by-value copies in AppProbeContext (QSettings is
        // reentrant-not-threadsafe).
        const QString npuPackSrc = m_settings.npuPackSource();
        const QString npuCacheRoot = m_storage.dataDir();
        m_probePool.start([this, id, test, snapshot, ops, npuPackSrc, npuCacheRoot] {
            // Discovery runs off the UI thread, never on it (§2.7).
            AppProbeContext ctx(snapshot, *ops, npuPackSrc, npuCacheRoot);
            const Availability availability = test->probe(ctx);
            const OptionSchema schema = effectiveOptionSchema(*test, ctx, availability);
            QMetaObject::invokeMethod(this, [this, id, availability, schema] { onProbeResult(id, availability, schema); });
        });
    }
    emit probingChanged();
}

void RunController::onProbeResult(const QString &id, const Availability &availability, const OptionSchema &schema)
{
    --m_probesPending;
    TestState &st = *stateOf(id);
    st.availability = availability;
    st.probed = true;
    if (!st.model) {
        st.model = std::make_unique<OptionsModel>(schema, &st.values);
        st.model->setSchema(schema);  // fills in the defaults
        connect(st.model.get(), &OptionsModel::valueEdited, this, [this] {
            ++m_hardwareRevision;
            emit hardwareChanged();
            emit estimateChanged();
            emit startabilityChanged();
            updatePreconditions();
        });
    } else {
        st.model->setSchema(schema);
    }
    m_selection.setAvailability(id, availability);
    ++m_hardwareRevision;
    emit hardwareChanged();
    emit estimateChanged();
    emit startabilityChanged();
    if (id == m_activeTab)
        emit activeTabChanged();  // the options model may have been created
    if (m_probesPending == 0)
        emit probingChanged();
    updatePreconditions();
}

OptionValues RunController::valuesFor(const QString &testId)
{
    TestState *st = stateOf(testId);
    if (!st)
        return {};
    // Fill gaps (a test never probed) from the schema's defaults.
    return st->model ? st->model->schema().withDefaults(st->values) : st->values;
}

void RunController::setOption(const QString &testId, const QString &key, const QVariant &value)
{
    TestState *st = stateOf(testId);
    if (st && st->model)
        st->model->setValue(key, value);
}

// ---------------------------------------------------------------- selection

void RunController::toggle(const QString &testId)
{
    if (testId == QLatin1StringView("npu"))
        m_npuUnticked = false;   // the user's own pick now
    m_selection.toggle(testId);
}

void RunController::selectAll()
{
    m_selection.selectAll();
}

void RunController::clearSelection()
{
    m_npuUnticked = false;
    m_selection.clear();
}

void RunController::onSelectionChanged()
{
    if (!m_startErrors.isEmpty()) {
        m_startErrors.clear();
        emit startErrorsChanged();
    }
    const QStringList now = m_selection.selectedIds();
    // The newly ticked test becomes the active tab (as in the mockup).
    QString newest;
    for (const QString &id : now) {
        if (!m_previousSelection.contains(id))
            newest = id;
    }
    m_previousSelection = now;
    if (!newest.isEmpty())
        m_activeTab = newest;
    else if (!now.contains(m_activeTab))
        m_activeTab = now.value(0);
    emit selectionChanged();
    emit activeTabChanged();
    emit estimateChanged();
    emit startabilityChanged();
    updatePreconditions();
}

RunController::HardwareRow RunController::hardwareRow(const Availability &a, bool probed)
{
    HardwareRow r;
    r.state = QStringLiteral("good");
    if (!probed) {
        r.state = QStringLiteral("partial");
        r.detail = tr("Checking…");
    } else if (a.state == Availability::State::Unavailable) {
        r.state = QStringLiteral("na");
        r.detail = Units::sentenceCase(a.reason);
    } else {
        if (a.state == Availability::State::Partial)
            r.state = QStringLiteral("partial");
        QStringList caps;
        for (const CapabilityItem &c : a.capabilities) {
            caps << c.label;
            // Something that needs attention isn't "Ready": the NPU without its model pack, a GPU with little video memory.
            if (c.tone == Tone::Warn) {
                r.state = QStringLiteral("partial");
                r.word = c.label.contains(QLatin1String("model pack"), Qt::CaseInsensitive) ? tr("Needs its models") : tr("Limited");
            }
        }
        r.detail = caps.isEmpty() ? a.reason : caps.join(QStringLiteral(", "));
        if (a.state == Availability::State::Partial && !a.reason.isEmpty() && !r.detail.contains(a.reason))
            r.detail += r.detail.isEmpty() ? a.reason : QStringLiteral(" (%1)").arg(a.reason);
    }
    if (r.word.isEmpty())
        r.word = r.state == QStringLiteral("na") ? tr("Not available") : r.state == QStringLiteral("partial") ? tr("Partly") : tr("Ready");
    return r;
}

QVariantList RunController::hardwareCheck() const
{
    QVariantList out;
    for (const QString &id : m_registry.ids()) {
        const TestState *st = stateOf(id);
        if (!st)
            continue;
        const ITest *t = m_registry.find(id);
        const HardwareRow row = hardwareRow(st->availability, st->probed);
        const QString &state = row.state, &detail = row.detail, &word = row.word;
        out.append(QVariantMap{{QStringLiteral("id"), id},
                               {QStringLiteral("name"), testName(id)},
                               {QStringLiteral("colorToken"), testColor(id)},
                               {QStringLiteral("state"), state},
                               {QStringLiteral("detail"), detail},
                               // What the Welcome window says beside the test ("Ready", "Needs its models", "Limited"...).
                               {QStringLiteral("word"), word},
                               // A placeholder (AI inference, Battery) is "Coming later", as on the Test page.
                               {QStringLiteral("comingLater"), t && t->info().comingLater},
                               {QStringLiteral("hint"), st->availability.hint ? st->availability.hint->text : QString()}});
    }
    return out;
}

QVariantList RunController::tabs() const
{
    QVariantList out;
    for (const QString &id : m_selection.selectedIds()) {
        out.append(QVariantMap{{QStringLiteral("id"), id},
                               {QStringLiteral("name"), testName(id)},
                               {QStringLiteral("colorToken"), testColor(id)}});
    }
    return out;
}

void RunController::setActiveTab(const QString &id)
{
    if (id == m_activeTab || !m_selection.selectedIds().contains(id))
        return;
    m_activeTab = id;
    emit activeTabChanged();
    updatePreconditions();
}

QObject *RunController::options()
{
    TestState *st = stateOf(m_activeTab);
    return st ? st->model.get() : nullptr;
}

// ---------------------------------------------------------------- estimate and start

QString RunController::estimateDuration() const
{
    if (selectedCount() == 0 || runsAloneSelected())
        return {};
    const QString text = estimateText();  // "estimated 4 min 30 s": the one place the sum is made
    return text.startsWith(tr("estimated ")) ? text.mid(tr("estimated ").size()) : text;
}

QString RunController::estimateText() const
{
    if (selectedCount() == 0)
        return {};
    if (runsAloneSelected())
        return tr("runs on its own until the battery is empty");
    qint64 secs = 0;
    for (const QString &id : m_selection.selectedIds()) {
        const ITest *t = m_registry.find(id);
        const TestState *st = stateOf(id);
        if (t) {
            OptionValues v = st ? st->values : OptionValues{};
            if (st && st->model)
                v = st->model->schema().withDefaults(st->values);
            secs += t->estimate(v).count();
        }
    }
    return tr("estimated %1").arg(sbdetail::durationText(secs));
}

QString RunController::estimateOf(const QString &testId)
{
    const ITest *t = m_registry.find(testId);
    if (!t)
        return {};
    const qint64 secs = t->estimate(valuesFor(testId)).count();
    return tr("~%1").arg(sbdetail::durationText(secs));
}

QString RunController::hardwareOf(const QString &testId) const
{
    const TestState *st = stateOf(testId);
    QString pick;
    if (st && st->model) {
        const OptionSchema schema = st->model->schema();
        const OptionValues values = schema.withDefaults(st->values);
        if (testId == QLatin1String("storage")) {
            pick = values.value(QStringLiteral("drive")).toString();
        } else if (testId == QLatin1String("gpu")) {
            const QString value = values.value(QStringLiteral("gpu")).toString();
            if (const OptionDef *def = schema.find(QStringLiteral("gpu")))
                if (const OptionItem *item = def->item(value))
                    pick = item->label;
        }
    }
    return hardwareText(testId, m_app.systemInfo().toJson(), pick);
}

QString RunController::runButtonText() const
{
    return runsAloneSelected() ? tr("Start battery run") : tr("Run selected tests");
}

QStringList RunController::validationErrors() const
{
    QStringList errors;
    for (const QString &id : m_selection.selectedIds()) {
        const ITest *t = m_registry.find(id);
        const TestState *st = stateOf(id);
        if (!t || !st || !st->probed)
            continue;
        const OptionValues v = st->model ? st->model->schema().withDefaults(st->values) : st->values;
        const OptionSchema schema = st->model ? st->model->schema() : OptionSchema{};
        for (const ValidationError &e : validateOptions(schema, v).errors)
            errors.append(QStringLiteral("%1: %2").arg(t->info().name, e.message));
        for (const ValidationError &e : t->validate(v).errors)
            errors.append(QStringLiteral("%1: %2").arg(t->info().name, e.message));
    }
    return errors;
}

void RunController::setSetupBusy(bool busy, const QString &reason)
{
    if (m_setupBusy == busy)
        return;
    m_setupBusy = busy;
    m_setupReason = reason;
    emit startabilityChanged();
}

void RunController::appendLog(const QString &testId, const QString &message)
{
    LogLine line;
    line.timestamp = QDateTime::currentDateTime();
    line.level = LogLevel::Error;
    line.testId = testId;
    line.message = message;
    m_log->append(line);
}

QStringList RunController::problems() const
{
    QStringList out;
    if (m_setupBusy)
        out.append(m_setupReason);
    if (m_app.authStateName() != QLatin1StringView("ready"))
        out.append(tr("Waiting for administrator access."));
    if (!m_storage.isOpen())
        out.append(tr("The history isn't open."));
    if (needsRestart())
        out.append(tr("A test stopped responding. Restart Syntheon to run tests again."));
    else if (running())
        out.append(tr("A run is already in progress."));
    out += validationErrors();
    for (const QVariant &p : m_preconditions) {
        const QVariantMap m = p.toMap();
        if (m.value(QStringLiteral("state")).toString() != QLatin1StringView("notmet"))
            continue;
        // The NPU's runtime: the setup button is on the Test page (and in the options), so say that.
        if (m.value(QStringLiteral("testId")).toString() == QLatin1StringView("npu") && m.value(QStringLiteral("id")).toString() == QLatin1StringView("runtime"))
            out.append(tr("The NPU test can't start yet. Set up the NPU, or untick it to run the other tests."));
        else
            out.append(QStringLiteral("%1: %2").arg(m.value(QStringLiteral("test")).toString(), m.value(QStringLiteral("label")).toString()));
    }
    return out;
}

bool RunController::canStart() const
{
    return selectedCount() > 0 && problems().isEmpty() && !probing() && !m_storageController.lockedBy(QStringLiteral("recovery"))
           && m_npuPack.phase() == QLatin1StringView("idle") && !m_npuPack.checking();
}

void RunController::updatePreconditions()
{
    // Paused during a run (they probe drives and runtimes); runFinished
    // refreshes them.
    if (running())
        return;
    QVariantList list;
    bool blocking = false;
    const auto ctx = makeProbeContext();
    for (const QString &id : m_selection.selectedIds()) {
        const ITest *t = m_registry.find(id);
        const TestState *st = stateOf(id);
        if (!t || !st || !st->probed)
            continue;
        const OptionValues v = st->model ? st->model->schema().withDefaults(st->values) : st->values;
        for (const Precondition &p : t->preconditions(v, *ctx)) {
            list.append(QVariantMap{{QStringLiteral("test"), t->info().name},
                                    {QStringLiteral("testId"), id},
                                    {QStringLiteral("id"), p.id},
                                    {QStringLiteral("label"), p.label},
                                    {QStringLiteral("state"), preconditionState(p.state)},
                                    {QStringLiteral("detail"), p.detail}});
            blocking = blocking || p.state == Precondition::State::NotMet;
        }
    }
    if (list != m_preconditions) {
        m_preconditions = list;
        emit preconditionsChanged();
        emit startabilityChanged();
    }
    m_preconditionsBlocking = blocking;
}

QVariantList RunController::preconditions() const
{
    QVariantList forTab;
    for (const QVariant &p : m_preconditions) {
        if (p.toMap().value(QStringLiteral("testId")).toString() == m_activeTab)
            forTab.append(p);
    }
    return forTab;
}

bool RunController::start()
{
    return startRun(true);
}

bool RunController::startRun(bool recordBusy)
{
    if (!m_startErrors.isEmpty()) {
        m_startErrors.clear();
        emit startErrorsChanged();
    }
    if (m_setupBusy) {
        m_startErrors = {m_setupReason};
        emit startErrorsChanged();
        emit startRefused(m_startErrors);
        return false;
    }
    // Recovery treats every 'running' row as a leftover: never start (and so
    // write one) until it has finished.
    if (m_storageController.lockedBy(QStringLiteral("recovery"))) {
        m_startErrors = {tr("Syntheon is still checking earlier runs. Try again in a moment.")};
        emit startErrorsChanged();
        emit startRefused(m_startErrors);
        return false;
    }
    Plan plan;
    for (const QString &id : m_selection.selectedIds())
        plan.append({id, valuesFor(id)});
    RunMeta meta;
    meta.appVersion = QStringLiteral(SYNTHEON_DISPLAY_VERSION);
    meta.appBuild = QStringLiteral(SYNTHEON_BUILD_ID);
    meta.system = m_app.snapshotForRun();
    // The load at the start goes into the run's own system information (free-form JSON), no schema
    // change. A start with no reading (nothing was watching) records nothing.
    // The load at the moment the run actually starts (not the one the dialog showed minutes before): a run that Wait started
    // after things settled records the quiet one. That the warning was shown is recorded separately.
    const BusyReading busy = m_busyMonitor.reading();
    if (recordBusy && (m_busyGate.warned() || busy.haveCpu || busy.haveDisk)) {
        meta.system.data = withBusyRecord(meta.system.data, busy, m_busyGate.warned(), m_busyGate.waited(), m_busyGate.ranAnyway());
        if (busy.haveCpu)
            qCInfo(lcRun) << "PC load at start:" << qRound(busy.cpuPercent) << "% of the processor"
                          << (m_busyGate.warned() ? "(warned)" : "(quiet)");
    }
    meta.npuPackSource = m_settings.npuPackSource();
    meta.npuCacheRoot = m_storage.dataDir();
    const auto result = m_orchestrator.start(plan, meta);
    if (!result.ok) {
        m_startErrors = result.errors;
        emit startErrorsChanged();
        emit startRefused(result.errors);
        return false;
    }
    // Sampling stops with the run; the next one starts from nothing.
    m_busyGate.reset();
    m_busyMonitor.clear();
    m_busySources.reset();
    m_busyTimer.stop();
    m_busyShown = {};
    emit busyChanged();
    m_app.setSection(QStringLiteral("progress"));
    return true;
}

// ---------------------------------------------------------------- the busy-PC check

QString RunController::busyState() const
{
    switch (m_busyGate.state()) {
    case BusyGate::State::Checking: return QStringLiteral("checking");
    case BusyGate::State::Busy: return QStringLiteral("busy");
    case BusyGate::State::Waiting: return QStringLiteral("waiting");
    case BusyGate::State::GaveUp: return QStringLiteral("gaveup");
    case BusyGate::State::Idle: break;
    }
    return {};
}

double RunController::busyNowSec() const
{
    return m_busyNow ? m_busyNow() : double(m_busyClock.elapsed()) / 1000.0;
}

QString RunController::busyDriveMount() const
{
    if (!m_selection.isSelected(QStringLiteral("storage")))
        return {};
    return const_cast<RunController *>(this)->valuesFor(QStringLiteral("storage")).value(QStringLiteral("drive")).toString();
}

void RunController::setBusySamplerForTest(std::function<BusySample()> sampler, std::function<double()> nowSec)
{
    m_busySampler = std::move(sampler);
    m_busyNow = std::move(nowSec);
}

void RunController::setBusyWatching(bool watching)
{
    m_busyWatching = watching;
    if (watching && !running() && !m_smoke) {
        if (!m_busyClock.isValid())
            m_busyClock.start();
        if (!m_busyTimer.isActive()) {
            m_busyTimer.setInterval(1000);
            connect(&m_busyTimer, &QTimer::timeout, this, &RunController::busyTick, Qt::UniqueConnection);
            m_busyTimer.start();
        }
    } else if (!watching && m_busyGate.state() == BusyGate::State::Idle) {
        m_busyTimer.stop();
        m_busyMonitor.clear();
        m_busySources.reset();
    }
}

void RunController::busyTick()
{
    if (running()) {
        m_busyTimer.stop();
        return;
    }
    // Readings taken while the hardware is being checked are dropped.
    if (probing()) {
        m_busyMonitor.clear();
        m_busySources.reset();
        return;
    }
    m_busyMonitor.setDiskRule(!busyDriveMount().isEmpty());
    m_busyMonitor.addSample(m_busySampler ? m_busySampler() : m_busySources.sample(busyDriveMount()));
    applyBusyOutcome(m_busyGate.tick(busyNowSec()));
}

void RunController::applyBusyOutcome(BusyGate::Outcome outcome)
{
    m_busyShown = m_busyGate.state() == BusyGate::State::Idle ? m_busyMonitor.reading() : m_busyGate.shown();
    emit busyChanged();
    if (outcome == BusyGate::Outcome::StartNow && !startRun(true)) {
        // Refused (the reasons show in the run bar): close the dialog, stay on the page.
        restoreNpuTick();
        m_busyGate.cancel();
        m_busyShown = {};
        emit busyChanged();
    }
}

void RunController::requestStart()
{
    // The unattended and smoke paths never come through here, and a PC with no readable load starts at once.
    if (m_smoke || running()) {
        start();
        return;
    }
    // An ask or a download is already open: nothing new starts under it.
    if (m_npuPack.phase() != QLatin1StringView("idle") || m_npuPack.checking())
        return;
    // The NPU's runtime is being installed: nothing starts under it (the reason is shown above the run bar).
    if (m_setupBusy)
        return;
    // The models come first, before the busy check, so that check still measures the PC right before the tests.
    if (m_selection.isSelected(QStringLiteral("npu")) && m_npuPack.needsModels()) {
        if (!m_startErrors.isEmpty()) {
            m_startErrors.clear();
            emit startErrorsChanged();
        }
        m_npuPack.ask();
        return;
    }
    continueRequestStart();
}

void RunController::continueRequestStart()
{
    // The download is over (or was skipped): the busy dialog and any refusal show on the Test page, where
    // the person can see them, not on the getting-ready screen.
    if (!running() && m_app.section() == QLatin1StringView("progress"))
        m_app.setSection(QStringLiteral("run"));
    m_busyMonitor.setDiskRule(!busyDriveMount().isEmpty());
    if (!m_busyClock.isValid())
        m_busyClock.start();
    const auto outcome = m_busyGate.press(busyNowSec());
    if (outcome == BusyGate::Outcome::Changed && !m_busyTimer.isActive()) {
        m_busyTimer.setInterval(1000);
        connect(&m_busyTimer, &QTimer::timeout, this, &RunController::busyTick, Qt::UniqueConnection);
        m_busyTimer.start();
    }
    applyBusyOutcome(outcome);
}

void RunController::restoreNpuTick()
{
    if (!m_npuUnticked)
        return;
    m_npuUnticked = false;
    m_selection.setSelected(QStringLiteral("npu"), true);
}

void RunController::onNpuPhaseChanged()
{
    emit startabilityChanged();
    if (m_npuPack.phase() != QLatin1StringView("downloading"))
        return;
    // The running screen takes over while the models download; the tests wait in "This run".
    QVector<RunQueueModel::Planned> plan;
    for (const QString &id : m_selection.selectedIds())
        plan.append({id, testName(id), testColor(id)});
    m_prepQueue->setPlan(plan);
    m_app.setSection(QStringLiteral("progress"));
}

void RunController::busyWait()
{
    applyBusyOutcome(m_busyGate.wait(busyNowSec()));
}

void RunController::busyKeepWaiting()
{
    applyBusyOutcome(m_busyGate.keepWaiting(busyNowSec()));
}

void RunController::busyRunAnyway()
{
    applyBusyOutcome(m_busyGate.runAnyway());
}

void RunController::busyCancel()
{
    restoreNpuTick();
    m_busyGate.cancel();
    m_busyShown = {};
    if (!m_busyWatching)
        m_busyTimer.stop();
    emit busyChanged();
}

void RunController::stop()
{
    m_orchestrator.stop();
}

// ---------------------------------------------------------------- smoke

// "(GPU: no API available on this runner: accepted; vulkan: N/A: …; dx12: N/A: …)" from the api.<api>.status metrics.
static QString gpuNaNote(const TestResult &result)
{
    QStringList apis;
    for (const char *api : {"vulkan", "dx12", "dx11", "opengl"}) {
        const Metric *m = result.metric(QStringLiteral("api.%1.status").arg(QLatin1String(api)));
        if (m && !m->isNumeric())
            apis << QStringLiteral("%1: %2").arg(QLatin1String(api), std::get<QString>(m->value));
    }
    return QStringLiteral("(GPU: no API available on this runner: accepted; %1)").arg(apis.join(QStringLiteral("; ")));
}

bool smokeAccepts(const TestResult &result)
{
    if (result.status == Status::Ok)
        return true;
    // The GPU test is NotAvailable when no API could run: on a CI runner that is just the environment
    // (no Vulkan driver, a desktop that may not make a flip swapchain, GDI-only OpenGL). An API Error
    // (a window that never appears, a signature outlier) is a Partial or Error result and is not accepted;
    // the D3D coverage is the WARP unit tests'.
    if (result.status == Status::NotAvailable && result.testId == QLatin1StringView("gpu"))
        return true;
    if (result.status != Status::Partial || result.testId != QLatin1StringView("ram"))
        return false;
    bool loadedNa = false;
    for (const SubResult &s : result.subResults) {
        if (s.status == Status::Ok)
            continue;
        if (s.id == QLatin1StringView("loaded") && s.status == Status::NotAvailable
            && s.reason == QLatin1StringView("needs at least two cores"))
            loadedNa = true;
        else
            return false;
    }
    return loadedNa;
}

void RunController::runSmoke()
{
    m_smoke = true;
    // Probe, then run everything once the probes are in.
    const auto begin = [this] {
        if (probing() || running() || m_smokeBatteryStarted || hasRun() || m_storageController.lockedBy(QStringLiteral("recovery")))
            return;
        m_selection.selectAll();
        if (!start()) {
            qCCritical(lcRun) << "smoke: couldn't start:" << m_startErrors;
            QCoreApplication::exit(1);
        }
    };
    connect(this, &RunController::probingChanged, this, begin);
    connect(&m_storageController, &StorageController::lockedChanged, this, begin);
    connect(this, &RunController::runFinished, this, [this](const QString &, const QString &status) {
        const RunRecord &run = currentRun();
        bool ok = status == QLatin1StringView("completed");
        for (const TestResult &t : run.tests) {
            if (smokeAccepts(t)) {
                if (t.status != Status::Ok)
                    qCInfo(lcRun) << "smoke:" << t.testId << "ended" << toKey(t.status) << t.statusReason
                                  << (t.testId == QLatin1StringView("gpu") ? gpuNaNote(t) : "(loaded latency needs two cores: accepted)");
                continue;
            }
            qCCritical(lcRun) << "smoke:" << t.testId << "ended" << toKey(t.status) << t.statusReason;
            ok = false;
        }
        if (!ok) {
            QCoreApplication::exit(1);
            return;
        }
        if (!m_smokeBatteryStarted) {
            // The exclusive stub, with its desktop override (D15).
            m_smokeBatteryStarted = true;
            m_selection.clear();
            m_selection.setSelected(QStringLiteral("battery"), true);
            setOption(QStringLiteral("battery"), QStringLiteral("override_preconditions"), true);
            if (!start()) {
                qCCritical(lcRun) << "smoke: couldn't start Battery:" << m_startErrors;
                QCoreApplication::exit(1);
            }
            return;
        }
        qCInfo(lcRun) << "smoke: all stubs ran; the history has" << m_storageController.runCount() << "runs";
        QCoreApplication::exit(m_storageController.runCount() == 2 ? 0 : 1);
    });
    refreshProbes();
}

} // namespace sb
