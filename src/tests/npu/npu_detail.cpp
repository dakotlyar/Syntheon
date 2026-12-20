// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU test's Detail page (Phase 4c design §12): the graphs-first layout
// with no chart (NPU has no frame-time curve / latency sweep), so — like
// Storage — "graphs first" is the KPI row + tables. Top to bottom: the KPI
// cards (NPU score + the three headline throughputs), the three-row Sub-tests
// weight + sub-score table with a bold total, a per-workload table (model +
// precision), the device table, and the notes. NotAvailable keeps NPU's own
// NaStateBlock (detail.h special-cases NPU, N9). Built only from the existing
// KpisBlock/TableBlock/NoteBlock/NaStateBlock.
#include "tests/npu/npu_test.h"

#include "core/units.h"
#include "tests/common/stub_test.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/formula_v1.h"
#include "tests/npu/formula_v2.h"
#include "tests/npu/ids.h"

#include <QStringList>

#include <cmath>

namespace sb::tests {

namespace {

const QString kDash = QStringLiteral("—");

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
    return s && s->score ? Units::format(*s->score, QStringLiteral("points"), false) : kDash;
}

QString statusText(const SubResult *s)
{
    if (!s)
        return QStringLiteral("Not run");
    switch (s->status) {
    case Status::Error: return QStringLiteral("Error");
    case Status::NotAvailable: return QStringLiteral("N/A");
    case Status::Cancelled: return QStringLiteral("Stopped");
    case Status::TimedOut: return QStringLiteral("Timed out");
    case Status::Interrupted: return QStringLiteral("Interrupted");
    case Status::NotRun: return QStringLiteral("Not run");
    case Status::Ok:
    case Status::Partial: break;
    }
    return kDash;
}

// The sub-test id ("classify") → the mockup's name ("Classify").
QString workloadName(const QString &id)
{
    if (const auto w = sb::npu::workloadFromId(QStringView{id}))
        return sb::npu::workloadLabel(*w);
    return id;
}

// A percentage for the weight line ("33.3%").
QString pct(double weight)
{
    QString s = QString::number(weight * 100.0, 'f', 1);
    if (s.endsWith(QLatin1StringView(".0")))
        s.chop(2);
    return s + QStringLiteral("%");
}


// "resnet50-int8 · INT8" → the model name / the precision.
QString modelName(const QString &modelText)
{
    return modelText.section(QStringLiteral(" · "), 0, 0);
}
QString modelPrecision(const QString &modelText)
{
    return modelText.section(QStringLiteral(" · "), 1, 1);
}

// The model.* key for one workload (classify/detect/llm).
const char *modelKey(sb::npu::Workload w)
{
    if (w == sb::npu::Workload::Detect)
        return "model.detect";
    if (w == sb::npu::Workload::Llm)
        return "model.llm";
    return "model.classify";
}

// The formatted headline value (e.g. "1,450 img/s"), or a dash.
QString formattedNumber(const Metric *m)
{
    if (!m || !m->isNumeric())
        return kDash;
    return Units::format(std::get<double>(m->value), m->unit, false) + QLatin1Char(' ') + m->unit;
}

} // namespace

DetailLayout NpuTest::detail(const TestResult &r) const
{
    // N/A state (§12 / N9): NPU keeps its own NaStateBlock; detail.h then keeps it.
    if (r.status == Status::NotAvailable) {
        DetailLayout d;
        d.subtitle = QStringLiteral("Not available on this machine");
        // Only "no NPU" (or an empty reason) warrants the specific title; every
        // other N/A reason (driver/runtime/vendor) gets the generic one — the
        // body carries the specific reason (and, for AMD, the setup URL).
        const QString noNpu = sb::npu::reasonString(sb::npu::NaReason::NoNpu);
        const QString title = (r.statusReason.isEmpty() || r.statusReason == noNpu)
            ? QStringLiteral("No supported NPU found")
            : QStringLiteral("NPU isn't available here");
        const QString why = r.statusReason.isEmpty() ? QStringLiteral("No supported NPU found") : r.statusReason;
        d.blocks.append({{}, NaStateBlock{title, why}});
        return d;
    }

    DetailLayout d;
    const QString vendor = text(r, "device.vendor");
    const QString device = text(r, "device.name");
    const QString driver = text(r, "device.driver");
    const QString runtime = text(r, "device.runtime");
    const QString engine = text(r, "engine.name");
    const QString pack = text(r, "models.pack_version");
    const bool scored = r.status == Status::Ok || r.status == Status::Partial;
    // Qualcomm's LLM rate leaves prompt processing out (Phase 4d §13.8.2): the page says so beside the number, so it isn't read
    // as the Intel figure, which includes it.
    const bool decodeOnly = sb::npu::formula_v1::rateBasisOf(r) == sb::npu::formula_v1::RateBasis::Decode;

    // The three headline throughputs (§9) on the Results row, with short labels.
    d.headlineMetrics = {QStringLiteral("classify.imgs"), QStringLiteral("detect.imgs"), QStringLiteral("llm.tps")};
    d.headlineLabels.insert(QStringLiteral("classify.imgs"), QStringLiteral("Classify"));
    d.headlineLabels.insert(QStringLiteral("detect.imgs"), QStringLiteral("Detect"));
    d.headlineLabels.insert(QStringLiteral("llm.tps"), decodeOnly ? QStringLiteral("LLM (decode only)") : QStringLiteral("LLM"));

    // Subtitle (§12): "Score 1,000 · Intel AI Boost · OpenVINO NPU · INT8/INT4".
    QStringList parts;
    if (!device.isEmpty())
        parts << device;
    if (!engine.isEmpty())
        parts << engine;
    QStringList precs;
    for (const char *key : {"model.classify", "model.detect", "model.llm"}) {
        const QString p = modelPrecision(text(r, key));
        if (!p.isEmpty() && !precs.contains(p))
            precs << p;
    }
    if (!precs.isEmpty())
        parts << precs.join(QLatin1Char('/'));
    else if (device.isEmpty() && engine.isEmpty())
        parts << QStringLiteral("NPU");
    d.subtitle = scoreSubtitle(r, parts);

    // 1. KPI cards (§12): the score, then the three headline throughputs.
    KpisBlock kpis;
    // (The score is on the page's score card, not repeated here.)
    const auto kpi = [&](const char *label, const char *key) {
        const Metric *m = metric(r, key);
        if (!m || !m->isNumeric())
            return;
        kpis.items.append({QLatin1StringView(label), DetailCell::literal(Units::format(std::get<double>(m->value), m->unit, false)),
                           m->unit});
    };
    kpi("Classification", "classify.imgs");
    kpi("Detection", "detect.imgs");
    kpi(decodeOnly ? "LLM generation (decode only)" : "LLM generation", "llm.tps");
    if (!kpis.items.isEmpty())
        d.blocks.append({{}, kpis});

    // 3. The engine note — about the run, so Tone::Good (not Neutral, which the
    // page would attach to the table before it, hiding it inside a collapsed
    // table; storage_detail.cpp:216).
    if (!engine.isEmpty())
        d.blocks.append({{}, NoteBlock{QStringLiteral("Dedicated NPU inference through %1. Each workload is the median of three "
                                                       "5-second windows; every window's output is verified before it is measured.")
                                            .arg(engine),
                                       Tone::Good}});

    // The one line about the request (Phase 4d §15.6): what the NPU was asked for before the first window, and what that cost in
    // CPU. Only results of the test that makes the request (version 2) carry it.
    if (const QString request = text(r, "npu.perf_request"); !request.isEmpty()) {
        QString line;
        if (request.startsWith(QLatin1String("amd:pmode-"))) {
            // AMD asks for a power mode and puts the old one back (Phase 4e §5): "amd:pmode-turbo" → "Turbo".
            QString mode = request.mid(int(sizeof("amd:pmode-")) - 1);
            if (!mode.isEmpty())
                mode[0] = mode.at(0).toUpper();
            line = QStringLiteral("NPU power mode set to %1 for the test, then put back").arg(mode);
        } else {
            line = QStringLiteral("Run at the NPU's top speed: %1")
                       .arg(request.endsWith(QLatin1String(":none")) ? QStringLiteral("nothing asked beyond the runtime's default") : request);
        }
        if (const Metric *cpu = metric(r, "npu.host_cpu"); cpu && cpu->isNumeric())
            line += QStringLiteral(" · average CPU use across the NPU test: %1 cores").arg(std::get<double>(cpu->value), 0, 'f', 1);
        d.blocks.append({{}, NoteBlock{line, Tone::Good}});
    }

    // What the LLM number isn't (AMD: not the reference model), beside the number rather than in a footnote.
    if (const QString llmNote = text(r, "llm.note"); !llmNote.isEmpty())
        d.blocks.append({{}, NoteBlock{llmNote, Tone::Warn}});

    // An AMD total over two workloads says so, once, and the weights below are the halves it is made of.
    const bool twoOfThree = text(r, "npu.score_basis") == QLatin1String("2_of_3") && sb::npu::formula_v2::isAmdTwoOfThree(r.subResults);
    if (twoOfThree)
        d.blocks.append({{}, NoteBlock{QStringLiteral("NPU score based on 2 of 3 tests: object detection isn't available on AMD NPUs yet."), Tone::Neutral}});

    // 4. What makes up the score (the page's breakdown card; no table repeats it).
    for (const GeometricGroup &g : sb::npu::formula_v1::groups()) {
        const SubResult *s = sub(r, g.id);
        const bool ran = s && s->status == Status::Ok;
        const Metric *m = g.metrics.isEmpty() ? nullptr : metric(r, g.metrics.first().metricKey.toLatin1().constData());
        const QString weight = twoOfThree ? (g.id == QLatin1String("detect") ? QStringLiteral("—") : pct(0.5)) : pct(g.weight);
        d.breakdown.rows.append({workloadName(g.id), weight, ran ? formattedNumber(m) : statusText(s), s ? s->score : std::nullopt});
    }

    // 5. Per-workload table (§12): model name + precision + the headline result
    // + the sub-score.
    TableBlock per;
    per.fullWidth = true;
    per.columns = {QStringLiteral("Workload"), QStringLiteral("Model"), QStringLiteral("Precision"), QStringLiteral("Result")};
    if (scored)
        per.columns << QStringLiteral("Sub-score");
    per.leftColumns = {1, 2};   // model + precision are text (like gpu_detail.cpp:602)
    QStringList perSummary;
    for (sb::npu::Workload w : sb::npu::kWorkloads) {
        const QString model = text(r, modelKey(w));
        const Metric *m = metric(r, sb::npu::key(w).toLatin1().constData());
        QString result = formattedNumber(m);
        if (decodeOnly && w == sb::npu::Workload::Llm && m && m->isNumeric())
            result += QStringLiteral(" (decode only)");
        QVector<DetailCell> cells{DetailCell::literal(sb::npu::workloadLabel(w)),
                                  DetailCell::literal(modelName(model).isEmpty() ? kDash : modelName(model)),
                                  DetailCell::literal(modelPrecision(model).isEmpty() ? kDash : modelPrecision(model)),
                                  DetailCell::literal(result)};
        if (scored)
            cells << DetailCell::literal(subScore(sub(r, sb::npu::workloadId(w))));
        per.rows.append(cells);
        perSummary << QStringLiteral("%1 %2").arg(sb::npu::workloadLabel(w), result);
    }
    per.summary = perSummary.join(QStringLiteral(" · "));
    d.blocks.append({QStringLiteral("Workloads"), per});

    // 6. Device table (§12): vendor/NPU/driver/runtime + engine + model pack.
    TableBlock dev;
    dev.columns = {QStringLiteral("Field"), QStringLiteral("Value")};
    dev.leftColumns = {1};   // the value column is text (like gpu_detail.cpp:648)
    const auto field = [&](const QString &label, const QString &v) {
        dev.rows.append({DetailCell::literal(label), DetailCell::literal(v.isEmpty() ? kDash : v)});
    };
    field(QStringLiteral("Vendor"), vendor);
    field(QStringLiteral("NPU"), device);
    field(QStringLiteral("Driver"), driver);
    field(QStringLiteral("Runtime"), runtime);
    field(QStringLiteral("Engine"), engine);
    field(QStringLiteral("Model pack"), pack);
    {
        QStringList s;
        for (const QString &v : {device, engine})
            if (!v.isEmpty())
                s << v;
        dev.summary = s.join(QStringLiteral(" · "));
    }
    d.blocks.append({QStringLiteral("Device"), dev});

    // 7. Notes (§12): the conditions.
    if (r.status == Status::Partial) {
        // Each failed sub-test's name + reason (copy ram_detail.cpp:592-607).
        // The test's own words come first; a sub-test whose
        // reason is already in them isn't said twice.
        const QString base = r.statusReason.isEmpty() ? QStringLiteral("No NPU score: not every workload ran") : r.statusReason;
        QStringList problems;
        for (const SubResult &s : r.subResults) {
            if (s.status == Status::Ok || (!s.reason.isEmpty() && base.contains(s.reason)))
                continue;
            problems << QStringLiteral("%1: %2").arg(workloadName(s.id),
                                                     s.reason.isEmpty() ? statusText(&s) : s.reason);
        }
        QString note = base + QLatin1Char('.');
        if (!problems.isEmpty())
            note += QLatin1Char(' ') + problems.join(QStringLiteral("; ")) + QLatin1Char('.');
        d.blocks.append({{}, NoteBlock{note, Tone::Warn}});
    } else if (r.status == Status::Error) {
        d.blocks.append({{}, NoteBlock{QStringLiteral("No NPU score: %1.").arg(r.statusReason.isEmpty() ? QStringLiteral("the test failed") : r.statusReason),
                                       Tone::Warn}});
    } else if (r.status == Status::Cancelled) {
        d.blocks.append({{}, NoteBlock{QStringLiteral("Stopped before the end: the workloads that finished are shown, without scores."),
                                       Tone::Warn}});
    } else if (r.status == Status::TimedOut || r.status == Status::Interrupted) {
        d.blocks.append({{}, NoteBlock{QStringLiteral("The test didn't finish: the workloads that finished are shown, without scores."),
                                       Tone::Warn}});
    }
    // Why there is no LLM score or NPU score on a decode-basis result (the reference isn't set yet, or the basis isn't known).
    if (const QString why = r.testVersion >= 2 ? sb::npu::formula_v2::scoreNote(r) : sb::npu::formula_v1::scoreNote(r); !why.isEmpty())
        d.blocks.append({{}, NoteBlock{why, Tone::Warn}});
    if (text(r, "power.source") == QLatin1StringView("Battery"))
        d.blocks.append({{}, NoteBlock{QStringLiteral("On battery"), Tone::Warn}});

    return d;
}

} // namespace sb::tests
