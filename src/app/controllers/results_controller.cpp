// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/controllers/results_controller.h"
#include "core/busy_monitor.h"

#include "app/controllers/run_controller.h"
#include "app/controllers/storage_controller.h"
#include "app/models/detail_blocks.h"
#include "app/models/log_filter_model.h"
#include "app/models/log_model.h"
#include "core/itest.h"
#include "core/result_json.h"
#include "core/results_view.h"
#include "core/safe_output.h"
#include "core/units.h"
#include "sysinfo/hardware_text.h"
#include "storage/run_repository.h"
#include "storage/storage.h"

#include <QLocale>
#include <QQmlEngine>

namespace sb {

namespace {

const QString kBattery = QStringLiteral("battery");

QString profileName(const QVariantMap &options)
{
    const QString p = options.value(QStringLiteral("profile")).toString();
    return p.isEmpty() ? QString() : p.left(1).toUpper() + p.mid(1);
}

} // namespace

ResultsController::ResultsController(RunController &run, Storage &storage, StorageController &storageController,
                                     QObject *parent)
    : QObject(parent), m_runController(run), m_storage(storage), m_storageController(storageController),
      m_logSource(std::make_unique<LogModel>(1000000)), m_logFilter(std::make_unique<LogFilterModel>())
{
    // logModel() hands this object to QML from an invokable; without this QML
    // would take ownership of it and delete it.
    QQmlEngine::setObjectOwnership(m_logFilter.get(), QQmlEngine::CppOwnership);
    QQmlEngine::setObjectOwnership(m_logSource.get(), QQmlEngine::CppOwnership);
    m_logSource->setNameResolver([this](const QString &id) { return m_runController.testName(id); });
    m_logFilter->setSourceModel(m_logSource.get());
    // "View results so far" follows the live run as tests finish.
    connect(&m_runController, &RunController::runUpdated, this, [this] {
        if (m_live)
            setRun(m_runController.currentRun(), true);
    });
    // A new run un-pins whatever was opened from History: Results follows the
    // session's run again, when it starts and when it finishes.
    connect(&m_runController, &RunController::runStarted, this, [this] { m_pinned = false; });
    connect(&m_runController, &RunController::runFinished, this, [this](const QString &uuid) {
        if (m_live || !m_run || !m_pinned)  // following this run (or nothing is open): show the stored copy
            openRun(uuid);
    });
    connect(&m_storageController, &StorageController::historyChanged, this, [this] {
        // A cleared history or a switched location: don't keep showing a run that is gone.
        if (m_run && !m_live && !openRun(uuid())) {
            closeDetail();
            if (openRun({}))  // the newest run that is left, if any
                return;
            m_run.reset();
            m_rows.clear();
            m_tabs.clear();
            m_detailBlocks.clear();
            emit runChanged();
            emit detailChanged();
        }
    });
}

ResultsController::~ResultsController() = default;

// ---------------------------------------------------------------- loading

bool ResultsController::openRun(const QString &uuid)
{
    if (!m_storage.isOpen())
        return false;
    RunRepository repo(m_storage.connection());
    QUuid id = QUuid::fromString(uuid);
    if (id.isNull()) {
        const auto latest = repo.latestRun();
        if (!latest)
            return false;
        id = *latest;
    }
    // The run in progress isn't final in the database yet; show the live copy.
    if (m_runController.running() && m_runController.currentRun().uuid == id) {
        setRun(m_runController.currentRun(), true);
        return true;
    }
    const auto run = repo.load(id);
    if (!run)
        return false;
    setRun(*run, false);
    return true;
}

bool ResultsController::openFromHistory(const QString &uuid)
{
    const bool ok = openRun(uuid);
    m_pinned = ok;
    if (ok)
        emit runChanged();
    return ok;
}

void ResultsController::openCurrent()
{
    m_pinned = false;
    if (m_runController.hasRun()) {
        setRun(m_runController.currentRun(), m_runController.running());
        return;
    }
    openRun({});
}

void ResultsController::setRun(RunRecord run, bool live)
{
    const QString previousDetail = m_detailId;
    const bool sameRun = m_run && m_run->uuid == run.uuid;
    m_run = std::move(run);
    m_live = live;
    if (!sameRun) {
        closeDetail();
        // A log dialog may be open on this run: the same run re-set (a live
        // run's update, or its stored copy at the end) keeps the lines it
        // shows; "View log" reloads them when it opens.
        m_logSource->clear();
    }
    rebuild();
    emit runChanged();
    // Keep the Detail page on the same test while a live run updates.
    // The page is only told when what it shows changed: a re-emit rebuilds it, which drops the chart hover and the keyboard focus
    // and most updates of a live run don't touch the shown test.
    if (sameRun && !previousDetail.isEmpty()) {
        const QVariantList blocks = m_detailBlocks;
        const QString title = m_detailTitle, subtitle = m_detailSubtitle, note = m_detailNote, color = m_detailColor;
        buildDetail();  // the same run keeps m_detailId (only a new run closes the page)
        if (m_detailBlocks != blocks || m_detailTitle != title || m_detailSubtitle != subtitle || m_detailNote != note || m_detailColor != color)
            emit detailChanged();
    } else {
        m_detailId.clear();
        m_detailBlocks.clear();
        emit detailChanged();
    }
    emit logChanged();
}

// ---------------------------------------------------------------- run summary

QString ResultsController::formatDate(const QDateTime &t)
{
    return QLocale(QLocale::English).toString(t.toLocalTime(), QStringLiteral("MMM d, yyyy, HH:mm"));
}

QString ResultsController::statusLabelFor(RunStatus s)
{
    switch (s) {
    case RunStatus::Running: return QStringLiteral("Running");
    case RunStatus::Completed: return {};
    case RunStatus::Stopped: return QStringLiteral("Stopped");
    case RunStatus::Interrupted: return QStringLiteral("Interrupted");
    case RunStatus::Recovered: return QStringLiteral("Recovered");
    }
    return {};
}

QString ResultsController::uuid() const
{
    return m_run ? m_run->uuid.toString(QUuid::WithoutBraces) : QString();
}

QVariantMap ResultsController::busyNote() const
{
    if (!m_run)
        return {};
    return busyNoteMap(*m_run, [this](const QString &id) { return m_runController.testName(id); });
}

QString ResultsController::heading() const
{
    if (!m_run)
        return tr("Results");
    const QString name = machineTitle(m_run->system.data);
    return name.isEmpty() ? title() : name;
}

QString ResultsController::meta() const
{
    if (!m_run)
        return tr("No saved runs yet.");
    QStringList parts;
    const QDateTime local = m_run->startedAt.toLocalTime();
    parts << (local.date() == QDate::currentDate() ? tr("Today, %1").arg(local.toString(QStringLiteral("HH:mm"))) : formatDate(m_run->startedAt));
    if (!m_live && m_run->finishedAt.isValid()) {
        const QString d = durationWords(m_run->startedAt.secsTo(m_run->finishedAt));
        if (!d.isEmpty())
            parts << d;
    }
    if (m_run->status == RunStatus::Stopped)
        parts << tr("stopped by you");
    else if (m_run->status == RunStatus::Interrupted)
        parts << tr("interrupted");
    const QJsonObject battery = m_run->system.data.value(QStringLiteral("battery")).toObject();
    if (battery.value(QStringLiteral("present")).toBool())  // a PC without a battery says nothing about power
        parts << (battery.value(QStringLiteral("ac_online")).toBool() ? tr("on AC power") : tr("on battery"));
    return parts.join(QStringLiteral(" · "));
}

QString ResultsController::storedHardware(const RunRecord &run, const TestResult &t) const
{
    // The part this run measured: the drive picked for Storage, the GPU the GPU test names. Never this PC.
    QString pick;
    if (t.testId == QLatin1String("storage"))
        pick = t.options.value(QStringLiteral("drive")).toString();
    else if (t.testId == QLatin1String("gpu"))
        if (const Metric *m = t.metric(QStringLiteral("gpu.name")); m && !m->isNumeric())
            pick = std::get<QString>(m->value);
    return hardwareText(t.testId, run.system.data, pick);
}

QString ResultsController::hardwareOf(const QString &testId) const
{
    if (!m_run)
        return {};
    for (const TestResult &t : m_run->tests)
        if (t.testId == testId)
            return storedHardware(*m_run, t);
    return {};
}

QString ResultsController::title() const
{
    return m_live ? tr("Results so far") : tr("Results");
}

QString ResultsController::subtitle() const
{
    if (!m_run)
        return tr("No saved runs yet.");
    const int n = int(m_run->tests.size());
    const QString machine = m_run->system.machineLabel;
    return QStringLiteral("%1 %2 · %3 · %4")
        .arg(m_live ? tr("Run started") : tr("Run of"), formatDate(m_run->startedAt),
             machine.isEmpty() ? tr("this machine") : machine, n == 1 ? tr("1 test") : tr("%1 tests").arg(n));
}

QString ResultsController::statusKey() const
{
    return m_run ? toKey(m_run->status) : QString();
}

QString ResultsController::statusLabel() const
{
    return m_run ? statusLabelFor(m_run->status) : QString();
}

std::optional<double> ResultsController::overallValue() const
{
    if (!m_run)
        return std::nullopt;
    if (m_run->overall)
        return m_run->overall;
    // A run in progress hasn't had its overall written yet.
    return computeOverall(m_run->tests, [this](const QString &id) {
        const ITest *t = m_runController.registry().find(id);
        return t && t->info().countsTowardOverall;
    });
}

QString ResultsController::overallText() const
{
    const auto v = overallValue();
    return v ? Units::format(*v, QStringLiteral("points"), false) : QStringLiteral("—");
}

bool ResultsController::overallPartial() const
{
    // N2: a Stopped run's overall is only what finished.
    return m_run && (m_live || isPartialRun(m_run->status)) && overallValue().has_value();
}

double ResultsController::scoredFraction() const
{
    if (!m_run || m_run->tests.isEmpty())
        return 0;
    int scored = 0;
    for (const TestResult &t : m_run->tests)
        scored += t.score ? 1 : 0;
    return double(scored) / double(m_run->tests.size());
}

QVariantMap ResultsController::exportJson(const QUrl &file) const
{
    const auto fail = [](const QString &why) { return QVariantMap{{QStringLiteral("ok"), false}, {QStringLiteral("text"), why}}; };
    if (!m_run)
        return fail(tr("There is no run to export."));
    if (m_live)
        return fail(tr("Wait for the run to finish, then export it."));
    const QString path = file.toLocalFile();
    if (path.isEmpty())
        return fail(tr("That isn't a place a file can be saved."));
    ResultJson in;
    in.source = QStringLiteral("gui");
    in.run = *m_run;
    in.tests = m_run->tests;
    if (m_run->requested) {
        in.requestedTests = m_run->requested->tests;
        in.requestedSubtests = m_run->requested->subtests;
    } else {
        // GUI runs and older history only have the plan rows and their effective options.
        for (const TestResult &t : m_run->tests) {
            in.requestedTests.append(t.testId);
            for (const QString &subId : selectedSubTests(t.options))
                in.requestedSubtests.append(t.testId + u'.' + subId);
        }
    }
    in.testName = [this](const QString &id) { return m_runController.testName(id); };
    const QString err = fs::writeOutputFile(path, resultToJsonBytes(in));
    if (!err.isEmpty())
        return fail(tr("Couldn't save the file. %1").arg(err));
    return QVariantMap{{QStringLiteral("ok"), true}, {QStringLiteral("text"), tr("Saved the result file.")}};
}

bool ResultsController::hasPartialSelection() const
{
    return m_run && std::any_of(m_run->tests.cbegin(), m_run->tests.cend(), [](const TestResult &t) { return isPartialSelection(t); });
}

QString ResultsController::overallNote() const
{
    if (!m_run)
        return {};
    if (m_live)
        return tr("Partial: sum of the scores so far");
    if (m_run->status == RunStatus::Stopped)
        return tr("Partial: the run was stopped");
    if (m_run->status == RunStatus::Interrupted)
        return tr("Partial: the run was interrupted");
    int scored = 0;
    for (const TestResult &t : m_run->tests)
        scored += t.score ? 1 : 0;
    if (scored == 0 && hasPartialSelection())
        return tr("Not all parts ran, so there's no total");
    return scored == 0 ? tr("Nothing produced a score") : tr("Sum of available test scores");
}

QString ResultsController::scoreText(const TestResult &t) const
{
    if (t.score)
        return Units::format(*t.score, QStringLiteral("points"), false);
    if (isPartialSelection(t))
        return tr("No total");
    switch (t.status) {
    case Status::NotAvailable: return QStringLiteral("N/A");
    case Status::Error: return tr("Error");
    case Status::Cancelled: return tr("Stopped");
    case Status::TimedOut: return tr("Timed out");
    case Status::Interrupted: return tr("Interrupted");
    case Status::NotRun: return tr("Not run");
    default: return QStringLiteral("—");
    }
}

QString ResultsController::rawSummary(const TestResult &t) const
{
    if (t.status != Status::Ok && t.status != Status::Partial) {
        // The score column already says it: a test stopped with the
        // orchestrator's default reason shows "Stopped" once, not twice (task 19).
        // By status and the stored constant, not the translated word.
        if (t.status == Status::Cancelled && t.statusReason == defaultStoppedReason())
            return {};
        return t.statusReason;
    }
    const ITest *test = m_runController.registry().find(t.testId);
    QStringList parts;
    const DetailLayout layout = test ? test->detail(t) : genericDetailLayout(t);
    for (const QString &key : layout.headlineMetrics) {
        const Metric *m = t.metric(key);
        if (!m)
            continue;
        parts.append(QStringLiteral("%1 %2").arg(layout.headlineLabels.value(key, m->label), formatMetric(t, key)));
        if (parts.size() == 3)
            break;
    }
    return parts.join(QStringLiteral(" · "));
}

void ResultsController::rebuild()
{
    m_rows.clear();
    m_ring.clear();
    m_tabs.clear();
    m_batteryRun.reset();
    if (!m_run)
        return;
    bool hasBattery = false;
    // The earlier runs of this machine, newest first, loaded only as far as a lookup needs them.
    QVector<QUuid> earlierIds;
    if (m_storage.isOpen()) {
        RunRepository repo(m_storage.connection());
        // A deliberate limit: the newest 200 runs are looked at, and changeSince loads at most 40 of those of this machine.
        for (const auto &s : repo.listRuns(0, 200)) {
            if (s.uuid != m_run->uuid && s.startedAt < m_run->startedAt && s.machineLabel == m_run->system.machineLabel)
                earlierIds.append(s.uuid);
        }
    }
    QHash<int, std::optional<RunRecord>> loaded;
    double highest = 0;
    for (const TestResult &t : std::as_const(m_run->tests))
        if (t.score)
            highest = std::max(highest, *t.score);
    for (const TestResult &t : std::as_const(m_run->tests)) {
        const QString token = m_runController.testColor(t.testId);
        const bool na = t.status == Status::NotAvailable;
        const bool ok = t.status == Status::Ok || t.status == Status::Partial;
        const bool sample = t.score && m_runController.isPlaceholder(t.testId);
        int at = 0;
        const ChangeSince change = changeSince(
            t, *m_run,
            [&]() -> std::optional<RunRecord> {
                if (at >= earlierIds.size())
                    return std::nullopt;
                const int i = at++;
                if (!loaded.contains(i)) {
                    RunRepository repo(m_storage.connection());
                    loaded.insert(i, repo.load(earlierIds[i]));
                }
                return loaded.value(i);
            });
        const QString toneName = change.kind == ChangeSince::Kind::Up ? QStringLiteral("good")
                                 : change.kind == ChangeSince::Kind::Down ? QStringLiteral("bad") : QStringLiteral("muted");
        const QString raw = rawSummary(t);
        const QString hardware = storedHardware(*m_run, t);
        // The line under the name: the part and the headline numbers, or why there is no score.
        QStringList second;
        if (ok) {
            if (!hardware.isEmpty())
                second << hardware;
            if (!raw.isEmpty())
                second << raw;
        } else {
            second << (t.statusReason.isEmpty() || t.statusReason == defaultStoppedReason() ? QString() : raw);
        }
        const QString stateTone = t.score ? QString() : (t.status == Status::Error || t.status == Status::TimedOut || t.status == Status::Interrupted)
                                                          ? QStringLiteral("bad") : t.status == Status::Cancelled ? QStringLiteral("warn") : QStringLiteral("muted");
        m_rows.append(QVariantMap{{QStringLiteral("testId"), t.testId},
                                  {QStringLiteral("name"), m_runController.testName(t.testId)},
                                  {QStringLiteral("colorToken"), token},
                                  {QStringLiteral("score"), scoreText(t)},
                                  {QStringLiteral("raw"), raw},
                                  {QStringLiteral("hardware"), hardware},
                                  {QStringLiteral("second"), second.join(QStringLiteral(" · "))},
                                  {QStringLiteral("bar"), (t.score && highest > 0) ? *t.score / highest : 0.0},
                                  {QStringLiteral("hasScore"), t.score.has_value()},
                                  {QStringLiteral("stateTone"), stateTone},
                                  {QStringLiteral("sample"), sample},
                                  {QStringLiteral("changeKind"), change.kind == ChangeSince::Kind::None ? QString() : toneName},
                                  {QStringLiteral("change"), change.text},
                                  {QStringLiteral("na"), na || !t.score},
                                  {QStringLiteral("status"), toKey(t.status)}});
        m_tabs.append(QVariantMap{{QStringLiteral("id"), t.testId},
                                  {QStringLiteral("name"), m_runController.testName(t.testId)},
                                  {QStringLiteral("colorToken"), token},
                                  {QStringLiteral("score"), t.score ? Units::format(*t.score, QStringLiteral("points"), false) : QString()},
                                  {QStringLiteral("na"), na},
                                  {QStringLiteral("separate"), false}});
        hasBattery = hasBattery || t.testId == kBattery;
    }
    buildRing();
    // D4 + N4: a "Battery" tab with the newest Battery run on or before this
    // run's date, labelled as coming from a separate run.
    if (!hasBattery && m_storage.isOpen()) {
        RunRepository repo(m_storage.connection());
        if (const auto id = repo.latestBatteryRun(m_run->startedAt)) {
            if (auto battery = repo.load(*id)) {
                m_batteryRun = std::move(battery);
                m_tabs.append(QVariantMap{{QStringLiteral("id"), kBattery},
                                          {QStringLiteral("name"), m_runController.testName(kBattery)},
                                          {QStringLiteral("colorToken"), m_runController.testColor(kBattery)},
                                          {QStringLiteral("na"), false},
                                          {QStringLiteral("separate"), true}});
            }
        }
    }
}

void ResultsController::buildRing()
{
    const auto counts = [this](const QString &id) {
        const ITest *t = m_runController.registry().find(id);
        return t && t->info().countsTowardOverall;
    };
    const RingModel ring = computeRing(m_run->tests, overallValue(), counts, m_live ? m_runController.plannedIds() : QStringList{},
                                       [this](const TestResult &t) { return t.score && m_runController.isPlaceholder(t.testId); });
    QVariantList arcs;
    for (const RingArc &a : ring.arcs) {
        arcs.append(QVariantMap{{QStringLiteral("testId"), a.testId},
                                {QStringLiteral("colorToken"), a.sample || ring.neutral ? QStringLiteral("na") : m_runController.testColor(a.testId)},
                                {QStringLiteral("start"), a.start},
                                {QStringLiteral("sweep"), a.sweep},
                                {QStringLiteral("share"), a.share},
                                {QStringLiteral("sample"), a.sample}});
    }
    QString center = overallText(), caption;
    switch (ring.kind) {
    case RingModel::Kind::Scored:
        caption = (m_live || isPartialRun(m_run->status)) ? tr("The sum of the tests that finished") : tr("The sum of your test scores");
        break;
    case RingModel::Kind::Nothing:
        center = QStringLiteral("—");
        caption = hasPartialSelection() ? tr("Not all parts ran, so there's no total") : tr("No test gave a score");
        break;
    case RingModel::Kind::Battery: {
        center = QStringLiteral("—");
        for (const TestResult &t : std::as_const(m_run->tests)) {
            if (const Metric *m = t.testId == kBattery ? t.metric(QStringLiteral("runtime")) : nullptr; m && m->isNumeric()) {
                const qint64 min = qint64(std::llround(std::get<double>(m->value)));
                center = QStringLiteral("%1 h %2 m").arg(min / 60).arg(min % 60, 2, 10, QLatin1Char('0'));
            }
        }
        caption = tr("Battery life isn't part of the overall score");
        break;
    }
    }
    const QString count = ring.kind == RingModel::Kind::Scored ? (ring.expected == 1 ? tr("1 of 1 test") : tr("%1 of %2 tests").arg(ring.scored).arg(ring.expected))
                          : QString();
    const QString text = ringDescription(
        ring, overallText(), [this](const QString &id) { return m_runController.testName(id); },
        [this](const RingArc &a) { return Units::format(a.score, QStringLiteral("points"), false); });
    m_ring = QVariantMap{{QStringLiteral("kind"), ring.kind == RingModel::Kind::Scored ? QStringLiteral("scored")
                                                  : ring.kind == RingModel::Kind::Battery ? QStringLiteral("battery") : QStringLiteral("nothing")},
                         {QStringLiteral("arcs"), arcs},
                         {QStringLiteral("filled"), ring.filledSweep},
                         {QStringLiteral("neutral"), ring.neutral},
                         {QStringLiteral("scored"), ring.scored},
                         {QStringLiteral("expected"), ring.expected},
                         {QStringLiteral("center"), center},
                         {QStringLiteral("caption"), caption},
                         {QStringLiteral("count"), count},
                         {QStringLiteral("text"), text}};
}

// ---------------------------------------------------------------- detail

void ResultsController::showDetail(const QString &testId)
{
    selectDetail(testId);
    if (!m_detailOpen) {
        m_detailOpen = true;
        emit detailOpenChanged();
    }
}

void ResultsController::closeDetail()
{
    if (m_detailOpen) {
        m_detailOpen = false;
        emit detailOpenChanged();
    }
}

void ResultsController::selectDetail(const QString &testId)
{
    m_detailId = testId;
    buildDetail();
    emit detailChanged();
}

void ResultsController::buildDetail()
{
    m_detailBlocks.clear();
    m_detailBreakdown.clear();
    m_detailScore.clear();
    m_detailHardware.clear();
    m_detailTitle.clear();
    m_detailSubtitle.clear();
    m_detailNote.clear();
    m_detailColor.clear();
    if (!m_run || m_detailId.isEmpty())
        return;

    const TestResult *result = nullptr;
    const RunRecord *source = &*m_run;
    for (const TestResult &t : std::as_const(m_run->tests)) {
        if (t.testId == m_detailId)
            result = &t;
    }
    if (!result && m_detailId == kBattery && m_batteryRun) {
        source = &*m_batteryRun;
        for (const TestResult &t : std::as_const(m_batteryRun->tests)) {
            if (t.testId == kBattery)
                result = &t;
        }
    }
    if (!result)
        return;

    const ITest *test = m_runController.registry().find(m_detailId);
    m_detailColor = m_runController.testColor(m_detailId);
    m_detailTitle = m_runController.testName(m_detailId);
    const DetailLayout layout =
        withNotAvailableState(test ? test->detail(*result) : genericDetailLayout(*result), *result, m_detailTitle);
    m_detailSubtitle = layout.subtitle;
    m_detailBlocks = buildDetailBlocks(layout, *result, m_detailColor);
    m_detailBreakdown = buildBreakdown(layout);
    m_detailScore = result->score ? Units::format(*result->score, QStringLiteral("points"), false) : scoreText(*result);
    m_detailHardware = storedHardware(*source, *result);
    if (source != &*m_run) {
        const QString profile = profileName(result->options);
        m_detailNote = tr("From a separate run · %1%2")
                           .arg(profile.isEmpty() ? QString() : profile + tr(" profile") + QStringLiteral(" · "),
                                formatDate(source->startedAt));
    }
}

// ---------------------------------------------------------------- the stored log (D16)

QObject *ResultsController::logModel()
{
    if (!m_run)
        return m_logFilter.get();
    if (m_live) {
        // The live ring buffer is what "View log" shows during a run.
        // A snapshot of the live buffer, with each line's own time.
        const auto *live = qobject_cast<LogModel *>(m_runController.log());
        m_logSource->setLines(live ? live->lines() : QVector<LogLine>{});
        return m_logFilter.get();
    }
    RunRepository repo(m_storage.connection());
    const auto id = repo.runId(m_run->uuid);
    m_logSource->setLines(id ? repo.loadLog(*id) : QVector<LogLine>{});
    return m_logFilter.get();
}

QVariantList ResultsController::logTests() const
{
    QVariantList out;
    if (!m_run)
        return out;
    for (const TestResult &t : std::as_const(m_run->tests)) {
        out.append(QVariantMap{{QStringLiteral("value"), t.testId}, {QStringLiteral("label"), m_runController.testName(t.testId)}});
    }
    return out;
}

} // namespace sb
