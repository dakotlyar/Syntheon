// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/controllers/compare_controller.h"

#include "app/controllers/results_controller.h"
#include "app/controllers/run_controller.h"
#include "app/controllers/storage_controller.h"
#include "app/models/detail_blocks.h"
#include "app/models/plain_names.h"
#include "core/itest.h"
#include "core/results_view.h"
#include "core/units.h"
#include "storage/run_repository.h"
#include "storage/storage.h"

#include <QLocale>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace sb {

namespace {

QString scoreCell(const TestResult *t)
{
    if (!t)
        return QStringLiteral("—");
    if (t->score)
        return Units::format(*t->score, QStringLiteral("points"), false);
    if (isPartialSelection(*t))
        return QObject::tr("No total");
    switch (t->status) {
    case Status::NotAvailable: return QStringLiteral("N/A");
    case Status::Error: return QStringLiteral("Error");
    case Status::Cancelled: return QStringLiteral("Stopped");
    case Status::TimedOut: return QStringLiteral("Timed out");
    case Status::Interrupted: return QStringLiteral("Interrupted");
    case Status::NotRun: return QStringLiteral("Not run");
    default: return QStringLiteral("—");
    }
}

QString dir(double pct, bool lowerIsBetter, bool neutral)
{
    if (neutral || std::fabs(pct) < 0.5)
        return QStringLiteral("none");
    const bool up = pct > 0;
    return up != lowerIsBetter ? QStringLiteral("good") : QStringLiteral("bad");
}

QSet<QString> selectionOf(const TestResult &result)
{
    const QStringList ids = selectedSubTests(result.options);
    return QSet<QString>(ids.cbegin(), ids.cend());
}

} // namespace

CompareController::CompareController(RunController &run, Storage &storage, StorageController &storageController, QObject *parent)
    : QObject(parent), m_run(run), m_storage(storage), m_storageController(storageController)
{
    // The compared runs disappear with the history.
    connect(&m_storageController, &StorageController::historyChanged, this, [this] {
        if (m_runs.isEmpty() || !m_storage.isOpen())
            return;
        RunRepository repo(m_storage.connection());
        QStringList alive;
        for (const RunRecord &r : std::as_const(m_runs)) {
            if (repo.runId(r.uuid))
                alive.append(r.uuid.toString(QUuid::WithoutBraces));
        }
        if (alive.size() != m_runs.size())
            setRuns(alive);
    });
}

QString CompareController::changeText(double pct, bool lowerIsBetter)
{
    if (!std::isfinite(pct))
        return {};  // NaN / inf: nothing sensible to say
    // llround of a huge double is undefined: cap what's displayed.
    constexpr double kCap = 99999;
    const long long r = std::llround(std::clamp(pct, -kCap, kCap));
    if (r == 0)
        return QStringLiteral("0%");
    QString text = QStringLiteral("%1%2%").arg(r > 0 ? QStringLiteral("+") : QString()).arg(r);
    if (lowerIsBetter && r > 0)
        text += QStringLiteral(" (worse)");
    return text;
}

QVariantMap CompareController::ringOf(const RunRecord &r) const
{
    const auto counts = [this](const QString &id) {
        const ITest *t = m_run.registry().find(id);
        return t && t->info().countsTowardOverall;
    };
    const RingModel ring = computeRing(r.tests, r.overall, counts, {}, [this](const TestResult &t) { return t.score && m_run.isPlaceholder(t.testId); });
    QVariantList arcs;
    for (const RingArc &a : ring.arcs)
        arcs.append(QVariantMap{{QStringLiteral("testId"), a.testId},
                                {QStringLiteral("colorToken"), a.sample || ring.neutral ? QStringLiteral("na") : m_run.testColor(a.testId)},
                                {QStringLiteral("start"), a.start},
                                {QStringLiteral("sweep"), a.sweep}});
    return QVariantMap{{QStringLiteral("kind"), ring.kind == RingModel::Kind::Scored ? QStringLiteral("scored") : QStringLiteral("nothing")},
                       {QStringLiteral("arcs"), arcs},
                       {QStringLiteral("center"), r.overall ? Units::format(*r.overall, QStringLiteral("points"), false) : QStringLiteral("—")},
                       {QStringLiteral("count"), QString()},
                       {QStringLiteral("text"), r.overall ? tr("Overall score %1").arg(Units::format(*r.overall, QStringLiteral("points"), false)) : tr("No score")}};
}

QString CompareController::baselineUuid() const
{
    return m_runs.isEmpty() ? QString() : m_runs[m_baseline].uuid.toString(QUuid::WithoutBraces);
}

QString CompareController::subtitle() const
{
    if (!valid())
        return tr("Pick two or more runs in History to compare them.");
    return tr("Comparing %1 runs. Changes are measured against the baseline, the oldest run unless you pick another.")
        .arg(m_runs.size());
}

QString CompareController::rawTestName() const
{
    return m_run.testName(m_rawTestId);
}

bool CompareController::setRuns(const QStringList &uuids)
{
    m_runs.clear();
    m_baseline = 0;  // set below: the oldest run
    if (m_storage.isOpen()) {
        RunRepository repo(m_storage.connection());
        for (const QString &id : uuids) {
            if (auto run = repo.load(QUuid::fromString(id)))
                m_runs.append(*run);
        }
    }
    std::sort(m_runs.begin(), m_runs.end(), [](const RunRecord &a, const RunRecord &b) { return a.startedAt > b.startedAt; });
    // The default baseline is the oldest run (the last, they are listed newest first): the newest is "This run", and a change
    // reads from the baseline to a run.
    m_baseline = m_runs.isEmpty() ? 0 : int(m_runs.size()) - 1;
    m_rawTestId.clear();
    rebuild();
    emit changed();
    emit rawChanged();
    return valid();
}

void CompareController::setBaseline(const QString &uuid)
{
    for (int i = 0; i < m_runs.size(); ++i) {
        if (m_runs[i].uuid.toString(QUuid::WithoutBraces) == uuid && i != m_baseline) {
            m_baseline = i;
            rebuild();
            emit changed();
            emit rawChanged();
            return;
        }
    }
}

void CompareController::setRawTest(const QString &testId)
{
    if (testId == m_rawTestId)
        return;
    m_rawTestId = testId;
    rebuildRaw();
    emit rawChanged();
}

const TestResult *CompareController::resultOf(const RunRecord &run, const QString &testId) const
{
    for (const TestResult &t : run.tests) {
        if (t.testId == testId)
            return &t;
    }
    return nullptr;
}

void CompareController::rebuild()
{
    m_runColumns.clear();
    m_scoreRows.clear();
    m_scoringChanged.clear();
    m_rawTests.clear();
    m_rawRows.clear();
    m_rawComparisonNote.clear();
    if (m_runs.isEmpty())
        return;

    for (int i = 0; i < m_runs.size(); ++i) {
        const RunRecord &r = m_runs[i];
        m_runColumns.append(QVariantMap{
            {QStringLiteral("uuid"), r.uuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("date"), ResultsController::formatDate(r.startedAt)},
            {QStringLiteral("machine"), r.system.machineLabel},
            // Two short header lines that tell same-day runs apart: the day, then
            // the time and the machine's host name ("13:38 · my-pc").
            {QStringLiteral("day"), QLocale(QLocale::English).toString(r.startedAt.toLocalTime(), QStringLiteral("MMM d, yyyy"))},
            {QStringLiteral("timeAndHost"),
             QLocale(QLocale::English).toString(r.startedAt.toLocalTime(), QStringLiteral("HH:mm"))
                 + (r.system.machineLabel.isEmpty() ? QString() : QStringLiteral(" · ") + r.system.machineLabel.section(QStringLiteral(" · "), 0, 0))},
            {QStringLiteral("status"), ResultsController::statusLabelFor(r.status)},
            {QStringLiteral("baseline"), i == m_baseline},
            // "Baseline", "This run" (the newest) or "Run 2", "Run 3" (in time order): what the header says above the machine.
            {QStringLiteral("overline"), i == m_baseline ? tr("Baseline")
                                         : (i == 0 || m_runs.size() == 2) ? tr("This run") : tr("Run %1").arg(i + 1)},
            {QStringLiteral("title"), r.system.machineLabel.isEmpty() ? ResultsController::formatDate(r.startedAt)
                                                                       : r.system.machineLabel.section(QStringLiteral(" · "), 0, 0)},
            {QStringLiteral("overallText"), r.overall ? Units::format(*r.overall, QStringLiteral("points"), false) : QStringLiteral("—")},
            {QStringLiteral("ring"), ringOf(r)},
        });
    }

    // Tests in registry order, then any a removed test left behind.
    QStringList ids = m_run.registry().ids();
    for (const RunRecord &r : std::as_const(m_runs)) {
        for (const TestResult &t : r.tests) {
            if (!ids.contains(t.testId))
                ids.append(t.testId);
        }
    }

    const RunRecord &base = m_runs[m_baseline];
    for (const QString &id : std::as_const(ids)) {
        bool anywhere = false;
        for (const RunRecord &r : std::as_const(m_runs))
            anywhere = anywhere || resultOf(r, id);
        if (!anywhere)
            continue;

        const TestResult *b = resultOf(base, id);
        QVariantList cells, bars;
        double maxScore = 0;
        for (const RunRecord &r : std::as_const(m_runs)) {
            if (const TestResult *t = resultOf(r, id); t && t->score)
                maxScore = std::max(maxScore, *t->score);
        }
        bool rowChanged = false;
        for (int i = 0; i < m_runs.size(); ++i) {
            const TestResult *t = resultOf(m_runs[i], id);
            QVariantMap cell{{QStringLiteral("text"), scoreCell(t)},
                             {QStringLiteral("na"), !t || !t->score},
                             {QStringLiteral("changeText"), QString()},
                             {QStringLiteral("direction"), QStringLiteral("none")},
                             {QStringLiteral("scoringChanged"), false}};
            // D6: another test or formula version than the baseline's.
            // (Only two scores can disagree about their scoring: a test with no score has nothing to mark.)
            if (t && b && t->score && b->score && (t->testVersion != b->testVersion || t->formulaVersion != b->formulaVersion)) {
                cell.insert(QStringLiteral("scoringChanged"), true);
                rowChanged = true;
            }
            // Only two results that both ended Ok are compared; a Partial or stopped one says nothing (as on Results).
            // And none where the scoring changed: those two scores were made differently, so a percentage would be a made-up one.
            if (i != m_baseline && t && b && t->status == Status::Ok && b->status == Status::Ok && t->score && b->score && *b->score != 0
                && !cell.value(QStringLiteral("scoringChanged")).toBool()) {
                const double pct = (*t->score - *b->score) / *b->score * 100.0;
                if (std::isfinite(pct)) {
                    cell.insert(QStringLiteral("changeText"), changeText(pct, false));
                    cell.insert(QStringLiteral("direction"), dir(pct, false, false));
                }
            }
            cells.append(cell);
            bars.append(t && t->score && maxScore > 0 ? *t->score / maxScore : 0.0);
        }
        if (rowChanged)
            m_scoringChanged.append(m_run.testName(id));
        m_scoreRows.append(QVariantMap{{QStringLiteral("testId"), id},
                                       {QStringLiteral("name"), m_run.testName(id)},
                                       {QStringLiteral("colorToken"), m_run.testColor(id)},
                                       {QStringLiteral("cells"), cells},
                                       {QStringLiteral("bars"), bars},
                                       {QStringLiteral("scoringChanged"), rowChanged},
                                       {QStringLiteral("overall"), false}});
    }

    // The overall row: partial marker for a Stopped run (N2).
    {
        QVariantList cells, bars;
        double maxOverall = 0;
        for (const RunRecord &r : std::as_const(m_runs)) {
            if (r.overall)
                maxOverall = std::max(maxOverall, *r.overall);
        }
        for (int i = 0; i < m_runs.size(); ++i) {
            const RunRecord &r = m_runs[i];
            QVariantMap cell{{QStringLiteral("text"), r.overall ? Units::format(*r.overall, QStringLiteral("points"), false) : QStringLiteral("—")},
                             {QStringLiteral("na"), !r.overall},
                             {QStringLiteral("changeText"), QString()},
                             {QStringLiteral("direction"), QStringLiteral("none")},
                             {QStringLiteral("scoringChanged"), false},
                             {QStringLiteral("partial"), isPartialRun(r.status) && r.overall.has_value()}};
            // The overall score has no change: it depends on which tests ran (design §8, item 9).
            cells.append(cell);
            bars.append(r.overall && maxOverall > 0 ? *r.overall / maxOverall : 0.0);
        }
        bool any = false;
        for (const RunRecord &r : std::as_const(m_runs))
            any = any || r.overall.has_value();
        if (any) {
            m_scoreRows.append(QVariantMap{{QStringLiteral("testId"), QStringLiteral("overall")},
                                           {QStringLiteral("name"), tr("Overall")},
                                           {QStringLiteral("colorToken"), QString()},
                                           {QStringLiteral("cells"), cells},
                                           {QStringLiteral("bars"), bars},
                                           {QStringLiteral("scoringChanged"), false},
                                           {QStringLiteral("overall"), true}});
        }
    }

    // Tests whose raw metrics can be compared (present with metrics in >= 1 run).
    for (const QString &id : std::as_const(ids)) {
        bool has = false;
        for (const RunRecord &r : std::as_const(m_runs)) {
            const TestResult *t = resultOf(r, id);
            has = has || (t && !t->metrics.isEmpty());
        }
        if (has)
            m_rawTests.append(QVariantMap{{QStringLiteral("value"), id}, {QStringLiteral("label"), m_run.testName(id)}});
    }
    if (m_rawTestId.isEmpty() || !std::any_of(m_rawTests.cbegin(), m_rawTests.cend(), [this](const QVariant &v) {
            return v.toMap().value(QStringLiteral("value")).toString() == m_rawTestId;
        })) {
        // Prefer a test every run has; else the first with metrics.
        m_rawTestId = m_rawTests.isEmpty() ? QString() : m_rawTests.first().toMap().value(QStringLiteral("value")).toString();
        for (const QVariant &v : std::as_const(m_rawTests)) {
            const QString id = v.toMap().value(QStringLiteral("value")).toString();
            bool all = true;
            for (const RunRecord &r : std::as_const(m_runs))
                all = all && resultOf(r, id) && !resultOf(r, id)->metrics.isEmpty();
            if (all) {
                m_rawTestId = id;
                break;
            }
        }
    }
    rebuildRaw();
}

void CompareController::rebuildRaw()
{
    m_rawRows.clear();
    m_rawComparisonNote.clear();
    if (m_runs.isEmpty() || m_rawTestId.isEmpty())
        return;
    // Metric keys in order of first appearance, baseline run first.
    QStringList keys;
    QVector<int> order{m_baseline};
    for (int i = 0; i < m_runs.size(); ++i) {
        if (i != m_baseline)
            order.append(i);
    }
    QHash<QString, const Metric *> firstSeen;
    for (int i : order) {
        const TestResult *t = resultOf(m_runs[i], m_rawTestId);
        if (!t)
            continue;
        for (const Metric &m : t->metrics) {
            if (!keys.contains(m.key)) {
                keys.append(m.key);
                firstSeen.insert(m.key, &m);
            }
        }
    }
    const TestResult *base = resultOf(m_runs[m_baseline], m_rawTestId);
    // Earlier Storage sub-tests can change drive state. Only compare like-for-like
    // selections; the CLI stores a full run (including an explicit select-all) as empty.
    QVector<bool> storageSelectionMismatch(m_runs.size(), false);
    if (base && m_rawTestId == QLatin1StringView("storage")) {
        const auto baseSelection = selectionOf(*base);
        for (int i = 0; i < m_runs.size(); ++i) {
            const TestResult *t = resultOf(m_runs[i], m_rawTestId);
            storageSelectionMismatch[i] = t && selectionOf(*t) != baseSelection;
        }
    }
    for (const QString &key : std::as_const(keys)) {
        const Metric *proto = firstSeen.value(key);
        const bool lower = proto->direction == Direction::LowerIsBetter;
        const bool neutral = proto->direction == Direction::Neutral;
        const Metric *bm = base ? base->metric(key) : nullptr;
        QVariantList cells;
        for (int i = 0; i < m_runs.size(); ++i) {
            const TestResult *t = resultOf(m_runs[i], m_rawTestId);
            const Metric *m = t ? t->metric(key) : nullptr;
            QVariantMap cell{{QStringLiteral("text"), t && m ? formatMetric(*t, key) : QStringLiteral("—")},
                             {QStringLiteral("changeText"), QString()},
                             {QStringLiteral("direction"), QStringLiteral("none")},
                             {QStringLiteral("notComparable"), false},
                             {QStringLiteral("scoringChanged"), false}};
            const bool numericPair = i != m_baseline && m && bm && m->isNumeric() && bm->isNumeric();
            if (numericPair && storageSelectionMismatch[i]) {
                cell.insert(QStringLiteral("notComparable"), true);
                if (m_rawComparisonNote.isEmpty())
                    m_rawComparisonNote = tr("Storage runs with different selections aren't comparable. Earlier parts of the test can change drive performance.");
            } else if (numericPair && std::get<double>(bm->value) != 0) {
                // A stopped or partial test keeps the measurements it made, but they are only compared when both tests ended
                // Ok (the same rule as the score rows). Across another test or formula version (and only between two
                // scored results) the "scoring changed" marker stands in for the difference. Text rows get neither.
                const bool bothOk = t && base && t->status == Status::Ok && base->status == Status::Ok;
                const bool changed = bothOk && t->score && base->score
                                     && (t->testVersion != base->testVersion || t->formulaVersion != base->formulaVersion);
                if (changed)
                    cell.insert(QStringLiteral("scoringChanged"), true);
                const double b = std::get<double>(bm->value);
                const double pct = (std::get<double>(m->value) - b) / std::fabs(b) * 100.0;
                if (bothOk && std::isfinite(pct) && !changed) {  // a NaN metric gets no change %; neither does one measured under another scoring
                    cell.insert(QStringLiteral("changeText"), changeText(pct, lower));
                    cell.insert(QStringLiteral("direction"), dir(pct, lower, neutral));
                }
            }
            cells.append(cell);
        }
        // The plain name first, the stored one beside it (display only).
        const PlainName plain = plainMeasurementName(metricDisplayName(proto->label, proto->key));
        m_rawRows.append(QVariantMap{{QStringLiteral("key"), proto->key}, {QStringLiteral("label"), plain.plain}, {QStringLiteral("technical"), plain.technical}, {QStringLiteral("cells"), cells}});
    }
}

} // namespace sb
