// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU Detail page (Phase 4c design §12, §15 tst_npu_detail): from a
// hand-built result — the subtitle names the device + engine, the KPI cards the
// score + three headline throughputs, the Sub-tests table three data rows + a
// bold total with sub-scores, the per-workload table the model name + precision,
// and a NotAvailable result keeps the NaStateBlock (N9).
#include "tests/npu/npu_test.h"

#include "core/detail.h"

#include <QTest>

using namespace sb;
using namespace sb::tests;

namespace {

TestResult mockupResult()
{
    TestResult r;
    r.testId = QStringLiteral("npu");
    r.status = Status::Ok;
    r.score = 1000;
    const auto num = [&](const char *key, const char *sub, double v, const char *unit) {
        r.metrics.append({QLatin1StringView(key), QLatin1StringView(sub), QString(), v, QLatin1StringView(unit),
                          Direction::Neutral, false});
    };
    const auto txt = [&](const char *key, const QString &v) {
        r.metrics.append({QLatin1StringView(key), {}, QString(), v, {}, Direction::Neutral, false});
    };
    txt("device.vendor", QStringLiteral("Intel"));
    txt("device.name", QStringLiteral("Intel AI Boost"));
    txt("device.driver", QStringLiteral("intel_vpu"));
    txt("device.runtime", QStringLiteral("2025.1.0"));
    txt("engine.name", QStringLiteral("openvino-npu"));
    txt("model.classify", QStringLiteral("resnet50-int8 · INT8"));
    txt("model.detect", QStringLiteral("yolov8n-int8 · INT8"));
    txt("model.llm", QStringLiteral("llm-1b-int4 · INT4"));
    txt("models.pack_version", QStringLiteral("1"));
    txt("power.source", QStringLiteral("AC"));
    num("classify.imgs", "classify", 1450.0, "img/s");
    num("classify.img0", "classify", 1430.0, "img/s");
    num("classify.img1", "classify", 1450.0, "img/s");
    num("classify.img2", "classify", 1470.0, "img/s");
    num("detect.imgs", "detect", 900.0, "img/s");
    num("llm.tps", "llm", 55.0, "tok/s");
    num("llm.ttft", "llm", 75.0, "ms");
    num("stability.spread", "", 2.1, "%");
    r.subResults = {{QStringLiteral("classify"), Status::Ok, {}, 1000.0},
                    {QStringLiteral("detect"), Status::Ok, {}, 1000.0},
                    {QStringLiteral("llm"), Status::Ok, {}, 1000.0}};
    return r;
}

const TableBlock *tableTitled(const DetailLayout &d, const QString &title)
{
    for (const DetailBlock &b : d.blocks)
        if (b.title == title)
            return std::get_if<TableBlock>(&b.content);
    return nullptr;
}

QStringList cells(const TableBlock &t, int row)
{
    QStringList out;
    for (const DetailCell &c : t.rows.value(row))
        out << c.text;
    return out;
}

} // namespace

class TestNpuDetail : public QObject
{
    Q_OBJECT

private slots:
    void completed()
    {
        NpuTest t;
        const DetailLayout d = t.detail(mockupResult());
        // Subtitle: the score plus the device + engine + precisions (§12).
        QVERIFY2(d.subtitle.contains(QLatin1StringView("Intel AI Boost")), qPrintable(d.subtitle));
        QVERIFY(d.subtitle.contains(QLatin1StringView("openvino-npu")));
        QVERIFY(d.subtitle.contains(QLatin1StringView("INT8/INT4")));

        // The headline metrics are the three throughputs.
        QCOMPARE(d.headlineMetrics, (QStringList{QStringLiteral("classify.imgs"), QStringLiteral("detect.imgs"),
                                                 QStringLiteral("llm.tps")}));

        for (const QString &key : d.headlineMetrics)  // the Results row shows a name, never the key
            QVERIFY2(!d.headlineLabels.value(key).isEmpty() && d.headlineLabels.value(key) != key, qPrintable(key));
        // KPI cards: the three headline numbers (§12); the score is on the page's score card.
        const auto &kpis = std::get<KpisBlock>(d.blocks.first().content);
        QCOMPARE(kpis.items.size(), 3);
        QCOMPARE(kpis.items.at(0).label, QStringLiteral("Classification"));
        QCOMPARE(kpis.items.at(1).label, QStringLiteral("Detection"));
        QCOMPARE(kpis.items.at(2).label, QStringLiteral("LLM generation"));

        // No Sub-tests table: the three workloads are the breakdown, each with its sub-score.
        QVERIFY(!tableTitled(d, QStringLiteral("Sub-tests")));
        QCOMPARE(d.breakdown.rows.size(), 3);
        QCOMPARE(d.breakdown.rows[0].name, QStringLiteral("Classify"));
        QCOMPARE(d.breakdown.rows[1].name, QStringLiteral("Detect"));
        QCOMPARE(d.breakdown.rows[2].name, QStringLiteral("LLM"));
        QCOMPARE(*d.breakdown.rows[0].score, 1000.0);

        // Per-workload table: Classify/Detect/LLM with model + precision + the
        // headline result + a Sub-score column (§12).
        const TableBlock *per = tableTitled(d, QStringLiteral("Workloads"));
        QVERIFY(per);
        QCOMPARE(per->columns, (QStringList{QStringLiteral("Workload"), QStringLiteral("Model"),
                                            QStringLiteral("Precision"), QStringLiteral("Result"),
                                            QStringLiteral("Sub-score")}));
        QCOMPARE(per->leftColumns, (QVector<int>{1, 2}));
        QVERIFY(!per->summary.isEmpty());
        QCOMPARE(cells(*per, 0), (QStringList{QStringLiteral("Classify"), QStringLiteral("resnet50-int8"),
                                              QStringLiteral("INT8"), QStringLiteral("1,450 img/s"),
                                              QStringLiteral("1,000")}));
        QCOMPARE(cells(*per, 1).at(0), QStringLiteral("Detect"));
        QCOMPARE(cells(*per, 1).at(1), QStringLiteral("yolov8n-int8"));
        QCOMPARE(cells(*per, 1).at(4), QStringLiteral("1,000"));
        QCOMPARE(cells(*per, 2).at(0), QStringLiteral("LLM"));
        QCOMPARE(cells(*per, 2).at(1), QStringLiteral("llm-1b-int4"));
        QCOMPARE(cells(*per, 2).at(2), QStringLiteral("INT4"));

        // Device table: vendor → NPU → driver → runtime + engine + model pack,
        // the Value column left-aligned with a summary.
        const TableBlock *dev = tableTitled(d, QStringLiteral("Device"));
        QVERIFY(dev);
        QCOMPARE(dev->leftColumns, (QVector<int>{1}));
        QVERIFY(!dev->summary.isEmpty());
        QCOMPARE(cells(*dev, 0), (QStringList{QStringLiteral("Vendor"), QStringLiteral("Intel")}));
        QCOMPARE(cells(*dev, 1), (QStringList{QStringLiteral("NPU"), QStringLiteral("Intel AI Boost")}));
        QCOMPARE(cells(*dev, 4).at(0), QStringLiteral("Engine"));
        QCOMPARE(cells(*dev, 5).at(1), QStringLiteral("1"));   // model pack

        // The weight line + engine note are present (Tone::Good engine note is
        // about the run, not buried in a collapsed table).
        bool engineNote = false;
        for (const DetailBlock &b : d.blocks) {
            if (const auto *n = std::get_if<NoteBlock>(&b.content)) {
                QVERIFY(!n->text.contains(QLatin1StringView("Classify 33.3%")));  // the weight line moved to the breakdown
                if (n->text.contains(QLatin1StringView("openvino-npu")) && n->tone == Tone::Good)
                    engineNote = true;
            }
        }
        QCOMPARE(d.breakdown.rows.size(), 3);
        QCOMPARE(d.breakdown.rows[0].name, QStringLiteral("Classify"));
        QCOMPARE(d.breakdown.rows[0].weight, QStringLiteral("33.3%"));
        QVERIFY(d.breakdown.rows[0].score.has_value());
        QVERIFY(engineNote);
    }

    // AMD (Phase 4e): no detect, an NPU total over the other two (said on the page), the LLM note beside the number, and the power-mode line.
    void anAmdResultSaysWhatIsMissingAndWhatWasAsked()
    {
        TestResult r = mockupResult();
        r.status = Status::Ok;
        r.statusReason.clear();
        r.metrics.append({QStringLiteral("npu.score_basis"), {}, QString(), QStringLiteral("2_of_3"), {}, Direction::Neutral, false});
        r.metrics.removeIf([](const Metric &m) { return m.key == QLatin1String("detect.imgs") || m.key == QLatin1String("model.detect"); });
        r.subResults[1] = {QStringLiteral("detect"), Status::NotAvailable, QStringLiteral("Object detection isn't available on AMD NPUs yet"), std::nullopt};
        r.metrics.append({QStringLiteral("llm.note"), {}, QString(), QStringLiteral("LLM: Llama 3.2 1B, not like for like."), {}, Direction::Neutral, false});
        r.metrics.append({QStringLiteral("npu.perf_request"), {}, QString(), QStringLiteral("amd:pmode-turbo"), {}, Direction::Neutral, false});
        NpuTest t;
        const DetailLayout d = t.detail(r);
        QStringList notes;
        for (const DetailBlock &b : d.blocks)
            if (const auto *n = std::get_if<NoteBlock>(&b.content))
                notes << n->text;
        const auto has = [&](const QString &part) {
            for (const QString &n : notes)
                if (n.contains(part))
                    return true;
            return false;
        };
        QVERIFY2(has(QStringLiteral("NPU power mode set to Turbo for the test, then put back")), qPrintable(notes.join('|')));
        QVERIFY(has(QStringLiteral("LLM: Llama 3.2 1B, not like for like.")));
        QVERIFY2(has(QStringLiteral("NPU score based on 2 of 3 tests: object detection isn't available on AMD NPUs yet.")), qPrintable(notes.join('|')));
        QVERIFY(!has(QStringLiteral("no NPU total")));
        QCOMPARE(d.breakdown.rows[0].weight, QStringLiteral("50%"));
        QCOMPARE(d.breakdown.rows[1].weight, QStringLiteral("—"));
        QCOMPARE(d.breakdown.rows[2].weight, QStringLiteral("50%"));
        // The detect reason is said once, not again after it.
        QVERIFY2(!has(QStringLiteral("Detect: Object detection")), qPrintable(notes.join('|')));
        QCOMPARE(d.breakdown.rows[1].value, QStringLiteral("N/A"));
        QVERIFY(!d.breakdown.rows[1].score);
    }

    void notAvailableKeepsNaStateBlock()
    {
        NpuTest t;
        const TestResult na = TestResult::notAvailable(QStringLiteral("No supported NPU found on this machine"));
        const DetailLayout d = t.detail(na);
        QVERIFY(std::holds_alternative<NaStateBlock>(d.blocks.first().content));
    }
};

QTEST_GUILESS_MAIN(TestNpuDetail)
#include "tst_npu_detail.moc"
