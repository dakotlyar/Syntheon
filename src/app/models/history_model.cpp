// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/models/history_model.h"

#include "app/controllers/results_controller.h"
#include "app/controllers/run_controller.h"
#include "app/controllers/storage_controller.h"
#include "core/units.h"
#include "storage/storage.h"

#include <algorithm>
#include <cmath>

namespace sb {

HistoryModel::HistoryModel(RunController &run, Storage &storage, StorageController &storageController, QObject *parent)
    : QAbstractListModel(parent), m_run(run), m_storage(storage), m_storageController(storageController)
{
    connect(&m_storageController, &StorageController::historyChanged, this, &HistoryModel::reload);
    connect(&m_run, &RunController::runFinished, this, &HistoryModel::reload);
}

int HistoryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_rows.size());
}

QString HistoryModel::testsText(const RunRepository::RunSummary &s) const
{
    if (s.kind == RunKind::Exclusive && s.testIds.size() == 1 && s.testIds.first() == QLatin1StringView("battery")) {
        const QString p = s.batteryProfile;
        return p.isEmpty() ? tr("Battery") : tr("Battery (%1)").arg(p.left(1).toUpper() + p.mid(1));
    }
    QStringList names;
    for (const QString &id : s.testIds)
        names.append(m_run.testName(id));
    return names.join(QStringLiteral(", "));
}

QString HistoryModel::overallText(const RunRepository::RunSummary &s) const
{
    // A Battery run's headline is its runtime, not a score (it doesn't count
    // toward the overall until Phase 8 decides).
    if (!s.overall && s.batteryMinutes) {
        const qint64 m = qint64(std::llround(*s.batteryMinutes));
        return QStringLiteral("%1 h %2 m").arg(m / 60).arg(m % 60, 2, 10, QLatin1Char('0'));
    }
    return s.overall ? Units::format(*s.overall, QStringLiteral("points"), false) : QStringLiteral("—");
}

HistoryModel::Note HistoryModel::describe(const RunRepository::RunSummary &s,
                                          const std::function<std::pair<int, int>(const QString &)> &versionsOf,
                                          const std::function<bool(const QString &)> &counts)
{
    Note n;
    const bool batteryRun = s.kind == RunKind::Exclusive && s.testIds.size() == 1 && s.testIds.first() == QLatin1StringView("battery");
    // A Battery run that was stopped or closed says so; one that ran to the end says how.
    if (batteryRun && (s.status == RunStatus::Completed || s.status == RunStatus::Recovered)) {
        n.battery = true;
        n.flag = QObject::tr("Battery");
        n.text = QObject::tr("Ran until the battery was empty");
        n.tone = QStringLiteral("muted");
        return n;
    }
    int scored = 0, expected = 0;
    bool older = false;
    for (const RunRepository::RunSummary::TestScore &t : s.tests) {
        if (!counts(t.testId))
            continue;
        if (t.status != Status::NotAvailable)
            ++expected;
        if (t.score)
            ++scored;
        // A test scored with another version than this build uses: its score can't be compared with today's.
        const auto [testV, formulaV] = versionsOf(t.testId);
        if (t.score && testV > 0 && t.testVersion > 0 && (t.testVersion != testV || t.formulaVersion != formulaV))
            older = true;
    }
    const QString tests = s.tests.size() == 1 ? QObject::tr("1 test") : QObject::tr("%1 tests").arg(s.tests.size());
    if (s.status == RunStatus::Interrupted && scored == 0) {
        n.text = QObject::tr("Syntheon closed during this run");
        n.tone = QStringLiteral("bad");
    } else if (batteryRun && s.status == RunStatus::Stopped) {
        n.flag = QObject::tr("Stopped");
        n.text = QObject::tr("Battery run stopped");
        n.tone = QStringLiteral("warn");
    } else if (isPartialRun(s.status)) {
        n.flag = s.status == RunStatus::Stopped ? QObject::tr("Stopped") : QObject::tr("Partial");
        n.text = QObject::tr("%1 of %2 tests").arg(scored).arg(std::max(expected, scored));
        n.tone = QStringLiteral("warn");
    } else if (s.status == RunStatus::Recovered) {
        n.flag = QObject::tr("Recovered");
        n.text = tests;
        n.tone = QStringLiteral("muted");
    } else if (!s.overall && std::any_of(s.tests.cbegin(), s.tests.cend(), [](const auto &t) { return t.partialSelection; })) {
        n.text = QObject::tr("Not all parts ran, so there's no total");
        n.tone = QStringLiteral("muted");
    } else if (!s.overall && scored == 0) {
        // Finished, but nothing gave a score: the row says so in words, not just "—".
        n.text = QObject::tr("No test gave a score");
        n.tone = QStringLiteral("warn");
    } else if (older) {
        n.flag = QObject::tr("Older scoring");
        n.tone = QStringLiteral("warn");
    } else {
        n.text = tests;
        n.tone = QStringLiteral("muted");
    }
    return n;
}

void HistoryModel::updateMax()
{
    m_maxOverall = 0;
    for (const RunRepository::RunSummary &s : std::as_const(m_rows))
        if (s.overall)
            m_maxOverall = std::max(m_maxOverall, *s.overall);
}

QVariant HistoryModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid))
        return {};
    const RunRepository::RunSummary &s = m_rows[index.row()];
    switch (role) {
    case UuidRole: return s.uuid.toString(QUuid::WithoutBraces);
    case DateRole: return ResultsController::formatDate(s.startedAt);
    case MachineRole: return s.machineLabel;
    case TestsRole: return testsText(s);
    case OverallRole: return overallText(s);
    case PartialRole: return isPartialRun(s.status) && s.overall.has_value();  // N2
    case StatusRole: return ResultsController::statusLabelFor(s.status);
    case CheckedRole: return m_checked.contains(s.uuid.toString(QUuid::WithoutBraces));
    case BarsRole: {
        QVariantList bars;
        if (!s.overall || m_maxOverall <= 0)
            return bars;
        for (const auto &t : s.tests) {
            const ITest *info = m_run.registry().find(t.testId);
            if (t.score && *t.score > 0 && info && info->info().countsTowardOverall)
                bars.append(QVariantMap{{QStringLiteral("testId"), t.testId},
                                        {QStringLiteral("colorToken"), m_run.testColor(t.testId)},
                                        {QStringLiteral("fraction"), *t.score / m_maxOverall}});
        }
        return bars;
    }
    case NoteRole: return note(s).text;
    case NoteToneRole: return note(s).tone;
    case FlagRole: return note(s).flag;
    case BatteryRole: return note(s).battery;
    default: return {};
    }
}

HistoryModel::Note HistoryModel::note(const RunRepository::RunSummary &s) const
{
    return describe(
        s,
        [this](const QString &id) {
            const ITest *t = m_run.registry().find(id);
            return t ? std::pair{t->info().testVersion, t->info().formulaVersion} : std::pair{0, 0};
        },
        [this](const QString &id) {
            const ITest *t = m_run.registry().find(id);
            return t && t->info().countsTowardOverall;
        });
}

QHash<int, QByteArray> HistoryModel::roleNames() const
{
    return {{UuidRole, "uuid"},       {DateRole, "date"},         {MachineRole, "machine"}, {TestsRole, "tests"},
            {OverallRole, "overall"}, {PartialRole, "partial"},   {StatusRole, "status"},   {CheckedRole, "checked"},
            {BarsRole, "bars"},       {NoteRole, "note"},         {NoteToneRole, "noteTone"}, {FlagRole, "flag"},
            {BatteryRole, "isBattery"}};
}

QVariantMap HistoryModel::latest() const
{
    if (!m_storage.isOpen())
        return {};
    RunRepository repo(m_storage.connection());
    // The newest run that has an overall score (a stopped run with nothing scored has none): its tests, and "partial" if it was.
    const auto rows = repo.listRuns(0, 50);
    const auto found = std::find_if(rows.cbegin(), rows.cend(), [](const RunRepository::RunSummary &r) { return r.overall.has_value(); });
    if (found == rows.cend())
        return {};
    const auto &s = *found;
    return {{QStringLiteral("uuid"), s.uuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("date"), ResultsController::formatDate(s.startedAt)},
            {QStringLiteral("overall"), overallText(s)},
            {QStringLiteral("partial"), isPartialRun(s.status) && s.overall.has_value()},
            {QStringLiteral("status"), ResultsController::statusLabelFor(s.status)},
            {QStringLiteral("testCount"), int(s.testIds.size())}};
}

bool HistoryModel::canFetchMore(const QModelIndex &parent) const
{
    return !parent.isValid() && m_fetched < m_total;
}

void HistoryModel::fetchMore(const QModelIndex &parent)
{
    if (parent.isValid() || !m_storage.isOpen())
        return;
    RunRepository repo(m_storage.connection());
    const auto page = repo.listRuns(m_fetched, kPageSize);
    if (page.isEmpty()) {
        m_total = m_fetched;  // the history shrank under us
        emit totalChanged();
        return;
    }
    m_fetched += int(page.size());
    // A run saved since the first page shifts the offsets: drop rows already shown.
    QSet<QUuid> shown;
    for (const RunRepository::RunSummary &s : std::as_const(m_rows))
        shown.insert(s.uuid);
    QVector<RunRepository::RunSummary> fresh;
    for (const RunRepository::RunSummary &s : page) {
        if (!shown.contains(s.uuid))
            fresh.append(s);
    }
    if (fresh.isEmpty())
        return;
    beginInsertRows({}, int(m_rows.size()), int(m_rows.size() + fresh.size() - 1));
    m_rows += fresh;
    endInsertRows();
    const double before = m_maxOverall;
    updateMax();
    if (m_maxOverall != before)
        emit dataChanged(index(0), index(int(m_rows.size()) - 1), {BarsRole});
}

void HistoryModel::reload()
{
    beginResetModel();
    m_rows.clear();
    m_total = 0;
    m_fetched = 0;
    if (m_storage.isOpen()) {
        RunRepository repo(m_storage.connection());
        m_total = std::max(0, repo.runCount());
        m_rows = repo.listRuns(0, kPageSize);
        m_fetched = int(m_rows.size());
    }
    // Drop ticks of runs that no longer exist.
    QSet<QString> alive;
    if (m_storage.isOpen()) {
        RunRepository repo(m_storage.connection());
        for (const QString &id : std::as_const(m_checked)) {
            if (repo.runId(QUuid::fromString(id)))
                alive.insert(id);
        }
    }
    m_checked = alive;
    updateMax();
    endResetModel();
    emit totalChanged();
    emit checkedChanged();
}

int HistoryModel::rowOf(const QString &uuid) const
{
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows[i].uuid.toString(QUuid::WithoutBraces) == uuid)
            return i;
    }
    return -1;
}

void HistoryModel::toggleChecked(const QString &uuid)
{
    if (m_checked.contains(uuid))
        m_checked.remove(uuid);
    else
        m_checked.insert(uuid);
    const int row = rowOf(uuid);
    if (row >= 0)
        emit dataChanged(index(row), index(row), {CheckedRole});
    emit checkedChanged();
}

void HistoryModel::clearChecked()
{
    if (m_checked.isEmpty())
        return;
    m_checked.clear();
    if (!m_rows.isEmpty())
        emit dataChanged(index(0), index(int(m_rows.size()) - 1), {CheckedRole});
    emit checkedChanged();
}

QString HistoryModel::compareText() const
{
    const int n = checkedCount();
    return n >= 2 ? tr("Compare %1 runs").arg(n) : tr("Pick 2 or more");
}

QStringList HistoryModel::checkedUuids() const
{
    // Newest first, like the table: by the row order, falling back to the set.
    QStringList out;
    for (const RunRepository::RunSummary &s : m_rows) {
        const QString id = s.uuid.toString(QUuid::WithoutBraces);
        if (m_checked.contains(id))
            out.append(id);
    }
    for (const QString &id : m_checked) {
        if (!out.contains(id))
            out.append(id);  // ticked on a page no longer loaded
    }
    return out;
}

} // namespace sb
