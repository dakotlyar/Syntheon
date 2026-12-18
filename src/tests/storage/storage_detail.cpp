// SPDX-License-Identifier: GPL-3.0-or-later
// The Storage test's Detail page (Phase 4b design §13 + the D8 mockup revision):
// the CrystalDiskMark-style grid (rows = the four seq/rnd patterns, columns =
// Read/Write, IOPS as the secondary metric on the random rows), a latency table
// and a mixed table (each with its sub-score and an explicit title), a
// "Sub-tests" weight line, a KPI block (score + the four headline numbers),
// the engine in the subtitle, and the cache-bypass / no-verify notes. Built
// only from the existing GridBlock/TableBlock/KpisBlock/NoteBlock (design N10);
// no new renderer.
#include "tests/storage/formula_v1.h"
#include "tests/storage/ids.h"
#include "tests/storage/storage_test.h"
#include "tests/common/stub_test.h"

#include "core/units.h"

namespace sb::tests {

namespace {

// The four grid rows (the mockup's shape): pattern, row label, small text.
struct GridRow {
    sb::storage::Pattern pattern;
    const char *label;
    const char *small;
};
constexpr GridRow kGridRows[] = {
    {sb::storage::Pattern::Seq1mQ8T1, "Seq 1M", "Q8T1"},
    {sb::storage::Pattern::Seq1mQ1T1, "Seq 1M", "Q1T1"},
    {sb::storage::Pattern::Rnd4kQ32T1, "Random 4K", "Q32T1"},
    {sb::storage::Pattern::Rnd4kQ1T1, "Random 4K", "Q1T1"},
};

bool hasIops(sb::storage::Pattern p)
{
    return p == sb::storage::Pattern::Rnd4kQ32T1 || p == sb::storage::Pattern::Rnd4kQ1T1;
}

const Metric *metric(const TestResult &r, const char *key)
{
    return r.metric(QLatin1StringView(key));
}

QString text(const TestResult &r, const char *key)
{
    const Metric *m = metric(r, key);
    if (!m || m->isNumeric())
        return {};
    return std::get<QString>(m->value);
}

const SubResult *sub(const TestResult &r, const QString &id)
{
    for (const SubResult &s : r.subResults)
        if (s.id == id)
            return &s;
    return nullptr;
}

QString subScore(const SubResult *s)
{
    return s && s->score ? Units::format(*s->score, QStringLiteral("points"), false) : QStringLiteral("—");
}

// A percentage ("12.5%", "15%") for the weight line.
QString pct(double weight)
{
    QString s = QString::number(weight * 100.0, 'f', 1);
    if (s.endsWith(QLatin1StringView(".0")))
        s.chop(2);
    return s + QStringLiteral("%");
}

// The concise sub-test name for the weight line / sub-tests table.
QString shortName(const QString &id)
{
    if (id == QLatin1StringView("seq1m_q8t1"))
        return QStringLiteral("Seq 1M Q8T1");
    if (id == QLatin1StringView("seq1m_q1t1"))
        return QStringLiteral("Seq 1M Q1T1");
    if (id == QLatin1StringView("rnd4k_q32t1"))
        return QStringLiteral("Rnd 4K Q32T1");
    if (id == QLatin1StringView("rnd4k_q1t1"))
        return QStringLiteral("Rnd 4K Q1T1");
    if (id == QLatin1StringView("mixed"))
        return QStringLiteral("Mixed");
    if (id == QLatin1StringView("latency"))
        return QStringLiteral("Latency");
    return id;
}

// The stored pattern name, so the screen can put its plain name first and keep this one beside it.
QString breakdownName(const QString &id)
{
    if (id == QLatin1StringView("seq1m_q8t1"))
        return QStringLiteral("Seq 1M Q8T1");
    if (id == QLatin1StringView("seq1m_q1t1"))
        return QStringLiteral("Seq 1M Q1T1");
    if (id == QLatin1StringView("rnd4k_q32t1"))
        return QStringLiteral("Random 4K Q32T1");
    if (id == QLatin1StringView("rnd4k_q1t1"))
        return QStringLiteral("Random 4K Q1T1");
    if (id == QLatin1StringView("mixed"))
        return QStringLiteral("Mixed 70/30 random");
    return QStringLiteral("Latency (4K Q1T1)");
}

QString statusWord(const SubResult *s)
{
    switch (s->status) {
    case Status::Error: return QStringLiteral("Error");
    case Status::NotAvailable: return QStringLiteral("N/A");
    case Status::Cancelled: return QStringLiteral("Stopped");
    case Status::TimedOut: return QStringLiteral("Timed out");
    case Status::Interrupted: return QStringLiteral("Interrupted");
    default: return QStringLiteral("Not run");
    }
}

} // namespace

DetailLayout StorageTest::detail(const TestResult &r) const
{
    DetailLayout d;
    const QString drive = r.options.value(kDriveKey).toString();
    const QString engine = text(r, "model.io");
    const QString kind = text(r, "target.kind");
    const QString wearGb = metric(r, "wear.write_gb") ? QString::number(std::llround(std::get<double>(metric(r, "wear.write_gb")->value))) : QString();
    const bool scored = r.status == Status::Ok || r.status == Status::Partial;

    // Subtitle: "Score 1,000 · <drive> · cache bypassed · <engine>" (§13).
    QStringList parts;
    parts << (drive.isEmpty() ? QStringLiteral("no drive") : drive);
    parts << QStringLiteral("cache bypassed");
    if (!engine.isEmpty())
        parts << engine;
    d.subtitle = scoreSubtitle(r, parts);

    // The four headline numbers (§13; the score is the first KPI).
    d.headlineMetrics = {QStringLiteral("seq1m_q8t1.read"), QStringLiteral("rnd4k_q32t1.read_iops"),
                         QStringLiteral("mixed.throughput"), QStringLiteral("latency.p50")};
    d.headlineLabels.insert(QStringLiteral("seq1m_q8t1.read"), QStringLiteral("Seq read"));
    d.headlineLabels.insert(QStringLiteral("rnd4k_q32t1.read_iops"), QStringLiteral("4K read"));
    d.headlineLabels.insert(QStringLiteral("mixed.throughput"), QStringLiteral("Mixed"));

    // KPIs: the score, then the four headline numbers in plain language (§13).
    KpisBlock kpis;
    if (r.score)
        kpis.items.append({QStringLiteral("Storage score"),
                           DetailCell::literal(Units::format(*r.score, QStringLiteral("points"), false)),
                           QStringLiteral("points")});
    auto kpi = [&](const char *label, const char *key, const QString &unit) {
        const Metric *m = metric(r, key);
        if (!m)
            return;
        const double v = std::get<double>(m->value);
        kpis.items.append({QLatin1StringView(label), DetailCell::literal(Units::format(v, unit, false)), unit});
    };
    kpi("Seq 1M Q8T1 read", "seq1m_q8t1.read", QStringLiteral("MB/s"));
    kpi("Random 4K Q32T1 read", "rnd4k_q32t1.read_iops", QStringLiteral("IOPS"));
    kpi("Mixed throughput", "mixed.throughput", QStringLiteral("MB/s"));
    kpi("p50 latency", "latency.p50", QStringLiteral("µs"));
    if (!kpis.items.isEmpty())
        d.blocks.append({{}, kpis});

    // The CrystalDiskMark-style grid (N10): rows = patterns, columns = Read/Write.
    GridBlock grid;
    grid.columnLabels = {QStringLiteral("Read"), QStringLiteral("Write")};
    for (const GridRow &row : kGridRows) {
        const QString read = sb::storage::key(row.pattern, sb::storage::Field::Read);
        if (!r.metric(read))
            continue;
        grid.rowLabels.append(QLatin1StringView(row.label));
        grid.rowSmallText.append(QLatin1StringView(row.small));
        grid.cells.append({{read, hasIops(row.pattern) ? sb::storage::key(row.pattern, sb::storage::Field::ReadIops) : QString()},
                           {sb::storage::key(row.pattern, sb::storage::Field::Write),
                            hasIops(row.pattern) ? sb::storage::key(row.pattern, sb::storage::Field::WriteIops) : QString()}});
    }
    if (!grid.rowLabels.isEmpty())
        d.blocks.append({QStringLiteral("Sequential and random"), grid});

    // Latency table with its sub-score (§13 / D8).
    if (r.metric(QStringLiteral("latency.p50"))) {
        TableBlock lat;
        lat.columns = {QStringLiteral("Latency (4K Q1T1 read)"), QStringLiteral("µs")};
        lat.rows = {{DetailCell::literal(QStringLiteral("p50")), DetailCell::metric(QStringLiteral("latency.p50"))},
                    {DetailCell::literal(QStringLiteral("p99")), DetailCell::metric(QStringLiteral("latency.p99"))},
                    {DetailCell::literal(QStringLiteral("p99.9")), DetailCell::metric(QStringLiteral("latency.p999"))}};
        if (scored)
            lat.rows.append(QVector<DetailCell>{DetailCell::literal(QStringLiteral("Score")), DetailCell::literal(subScore(sub(r, QStringLiteral("latency"))))});
        lat.summary = QStringLiteral("p50 %1").arg(Units::format(std::get<double>(metric(r, "latency.p50")->value), QStringLiteral("µs"), false));
        d.blocks.append({QStringLiteral("Latency (4K Q1T1 read)"), lat});
    }

    // Mixed table with its score (§13 / D8).
    if (r.metric(QStringLiteral("mixed.throughput"))) {
        TableBlock mixed;
        mixed.columns = {QStringLiteral("Mixed 70/30 random"), QStringLiteral("Result")};
        mixed.rows = {{DetailCell::literal(QStringLiteral("Throughput")), DetailCell::metric(QStringLiteral("mixed.throughput"))},
                      {DetailCell::literal(QStringLiteral("IOPS")), DetailCell::metric(QStringLiteral("mixed.iops"))}};
        if (scored)
            mixed.rows.append(QVector<DetailCell>{DetailCell::literal(QStringLiteral("Score")), DetailCell::literal(subScore(sub(r, QStringLiteral("mixed"))))});
        mixed.summary = QStringLiteral("throughput %1").arg(Units::format(std::get<double>(metric(r, "mixed.throughput")->value), QStringLiteral("MB/s"), false));
        d.blocks.append({QStringLiteral("Mixed 70/30 random"), mixed});
    }

    // The Sub-tests weight + sub-score table (the D8 "SCORE column" surface).
    TableBlock groups;
    groups.columns = {QStringLiteral("Sub-test"), QStringLiteral("Weight")};
    if (scored)
        groups.columns << QStringLiteral("Sub-score");
    QStringList summaryParts;
    for (const GeometricGroup &g : sb::storage::formula_v1::groups()) {
        QVector<DetailCell> cells{DetailCell::literal(shortName(g.id)), DetailCell::literal(pct(g.weight))};
        if (scored)
            cells << DetailCell::literal(subScore(sub(r, g.id)));
        groups.rows.append(cells);
        {
            // What makes up the score: the stored pattern name, its weight, the number measured, the sub-score.
            const auto number = [&](const char *key, const QString &unit, const QString &what) {
                const Metric *m = metric(r, key);
                return m ? Units::format(std::get<double>(m->value), unit, true) + what : QString();
            };
            QString value;
            if (g.id == QLatin1StringView("seq1m_q8t1") || g.id == QLatin1StringView("seq1m_q1t1"))
                value = number(g.id == QLatin1StringView("seq1m_q8t1") ? "seq1m_q8t1.read" : "seq1m_q1t1.read", QStringLiteral("MB/s"), QStringLiteral(" read"));
            else if (g.id == QLatin1StringView("rnd4k_q32t1"))
                value = number("rnd4k_q32t1.read_iops", QStringLiteral("IOPS"), QStringLiteral(" read"));
            else if (g.id == QLatin1StringView("rnd4k_q1t1"))
                value = number("rnd4k_q1t1.read_iops", QStringLiteral("IOPS"), QStringLiteral(" read"));
            else if (g.id == QLatin1StringView("mixed"))
                value = number("mixed.throughput", QStringLiteral("MB/s"), QString());
            else if (g.id == QLatin1StringView("latency"))
                value = number("latency.p50", QStringLiteral("µs"), QStringLiteral(" typical"));
            const SubResult *sr = sub(r, g.id);
            if (value.isEmpty() || !sr || sr->status != Status::Ok)
                value = sr && sr->status != Status::Ok ? statusWord(sr) : QStringLiteral("Not run");
            d.breakdown.rows.append({breakdownName(g.id), pct(g.weight), value, sr ? sr->score : std::nullopt});
        }
        if (scored)
            summaryParts << QStringLiteral("%1 %2").arg(shortName(g.id), subScore(sub(r, g.id)));
    }
    if (scored)
        groups.summary = summaryParts.join(QStringLiteral(" · "));
    d.blocks.append({QStringLiteral("Sub-tests"), groups});

    // The notes (§13): cache bypassed, no data verification, the write
    // footprint, and the HDD caveat (a Warn note, so it surfaces rather than
    // hiding in a collapsed table).
    QString note = QStringLiteral("Cache bypassed (O_DIRECT / unbuffered I/O); data not verified");
    if (!wearGb.isEmpty())
        note += QStringLiteral("; writes about %1 GB").arg(wearGb);
    note += QStringLiteral(".");
    d.blocks.append({{}, NoteBlock{note, Tone::Good}});
    if (kind == QLatin1StringView("HDD"))
        d.blocks.append({{}, NoteBlock{QStringLiteral("The sequential patterns dominate on a spinning disk; for 4 KiB "
                                                       "random I/O, an SSD is the meaningful comparison."),
                                       Tone::Warn}});

    return d;
}

} // namespace sb::tests
