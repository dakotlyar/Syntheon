// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU score, formula v1 (Phase 4c design §10, §14.1, §15): at the anchors
// everything is 1000; the three equal-third groups act as elasticities
// (2^(1/3)); a missing metric drops its group and the total; llm.ttft is
// reported, not scored; a Partial keeps sub-scores and drops the total.
#include "tests/npu/formula_v1.h"
#include "tests/npu/formula_v2.h"

#include <QTest>

#include <cmath>

using namespace sb;
using namespace sb::npu::formula_v1;

class TestNpuFormula : public QObject
{
    Q_OBJECT

private:
    static TestResult atAnchors()
    {
        TestResult r;
        r.status = Status::Ok;
        for (const GeometricGroup &g : groups())
            for (const GeometricMetric &m : g.metrics)
                r.metrics.append({m.metricKey, g.id, QString(), m.anchor, QString(), Direction::Neutral, false});
        r.subResults = {{QStringLiteral("classify"), Status::Ok, {}, {}},
                        {QStringLiteral("detect"), Status::Ok, {}, {}},
                        {QStringLiteral("llm"), Status::Ok, {}, {}}};
        return r;
    }

    static void setMetric(TestResult &r, const char *key, double factor)
    {
        for (Metric &m : r.metrics)
            if (m.key == QLatin1StringView(key))
                m.value = std::get<double>(m.value) * factor;
    }

private slots:
    void atAnchorsIsOneThousand()
    {
        const ScoreBreakdown b = score(atAnchors());
        QVERIFY(b.total);
        QCOMPARE(*b.total, 1000.0);
        QCOMPARE(b.subScores.size(), 3);
        for (const double s : b.subScores)
            QCOMPARE(s, 1000.0);
    }

    void weightsSumToOne()
    {
        double gw = 0;
        for (const GeometricGroup &g : groups()) {
            gw += g.weight;
            double mw = 0;
            for (const GeometricMetric &m : g.metrics) {
                mw += m.weight;
                QVERIFY(!m.lowerIsBetter);   // all three scored metrics are higher-is-better
            }
            QVERIFY(std::abs(mw - 1) < 1e-12);
        }
        QVERIFY(std::abs(gw - 1) < 1e-12);
        QCOMPARE(groups().size(), 3);
        QCOMPARE(groups().at(0).id, QStringLiteral("classify"));
        QCOMPARE(groups().at(1).id, QStringLiteral("detect"));
        QCOMPARE(groups().at(2).id, QStringLiteral("llm"));
    }

    void groupsMatchTheDesign()
    {
        const QVector<GeometricGroup> &g = groups();
        for (const GeometricGroup &gr : g)
            QCOMPARE(gr.weight, 1.0 / 3.0);
        QCOMPARE(g.at(0).metrics[0].metricKey, QStringLiteral("classify.imgs"));
        QCOMPARE(g.at(0).metrics[0].weight, 1.0);
        QCOMPARE(g.at(1).metrics[0].metricKey, QStringLiteral("detect.imgs"));
        QCOMPARE(g.at(2).metrics[0].metricKey, QStringLiteral("llm.tps"));
        // The task-19 calibration anchors, frozen in formula_v1.cpp (the exact
        // digits, so a revert to a placeholder like 1.0 fails the test — the
        // same discipline as tst_storage_formula.cpp).
        QCOMPARE(g.at(0).metrics[0].anchor, 824.150456);
        QCOMPARE(g.at(1).metrics[0].anchor, 445.047930);
        QCOMPARE(g.at(2).metrics[0].anchor, 50.229020);
        QCOMPARE(g.at(1).metrics[0].weight, 1.0);
        QCOMPARE(g.at(2).metrics[0].weight, 1.0);
    }

    // ---- Phase 4d §13.8: the decode basis. Nothing existing moves; the new path fails closed.

    static TestResult withRates(double classify, double detect, double llm)
    {
        TestResult r;
        r.status = Status::Ok;
        r.metrics.append({QStringLiteral("classify.imgs"), QStringLiteral("classify"), QString(), classify, QString(), Direction::Neutral, false});
        r.metrics.append({QStringLiteral("detect.imgs"), QStringLiteral("detect"), QString(), detect, QString(), Direction::Neutral, false});
        r.metrics.append({QStringLiteral("llm.tps"), QStringLiteral("llm"), QString(), llm, QString(), Direction::Neutral, false});
        r.subResults = {{QStringLiteral("classify"), Status::Ok, {}, {}},
                        {QStringLiteral("detect"), Status::Ok, {}, {}},
                        {QStringLiteral("llm"), Status::Ok, {}, {}}};
        return r;
    }
    static void setBasis(TestResult &r, const QString &basis)
    {
        r.metrics.append({QStringLiteral("llm.rate_basis"), {}, QStringLiteral("LLM rate basis"), basis, {}, Direction::Neutral, false});
    }

    void everyExistingResultScoresAsItAlwaysDid()
    {
        // The golden check: these results carry no llm.rate_basis (every stored Intel result), so they take the original path.
        // The numbers were computed from the anchors by hand (round(1000 x exp(mean of ln(r/A)))), not by this code.
        struct Case { double c, d, l; double total; double sc, sd, sl; };
        for (const Case &k : {Case{1450, 900, 55, 1574, 1759, 2022, 1095}, Case{1000, 300, 40, 867, 1213, 674, 796},
                              Case{2400, 1300, 90.5, 2484, 2912, 2921, 1802}, Case{700, 500, 60, 1045, 849, 1123, 1195},
                              Case{824.150456, 445.047930, 50.229020, 1000, 1000, 1000, 1000}}) {
            const TestResult r = withRates(k.c, k.d, k.l);
            QCOMPARE(rateBasisOf(r), RateBasis::Window);
            QVERIFY(scoreNote(r).isEmpty());
            const ScoreBreakdown b = score(r);
            QVERIFY(b.total);
            QCOMPARE(*b.total, k.total);
            QCOMPARE(b.subScores.value(QStringLiteral("classify")), k.sc);
            QCOMPARE(b.subScores.value(QStringLiteral("detect")), k.sd);
            QCOMPARE(b.subScores.value(QStringLiteral("llm")), k.sl);
            // Saying "window" outright is the same thing.
            TestResult w = r;
            setBasis(w, QStringLiteral("window"));
            QCOMPARE(score(w), b);
        }
        // formulaVersion didn't move, and the window anchor is still the 4c one.
        QCOMPARE(groups().at(2).metrics[0].anchor, 50.229020);
    }

    void theDecodeAnchorIsNotSetYet()
    {
        QCOMPARE(llmDecodeAnchor(), 0.0);   // the owner approves the value (article 4); a one-line commit sets it
    }

    void aDecodeResultWithTheAnchorNotSetHasNoLlmScoreAndNoTotal()
    {
        TestResult r = withRates(1000, 500, 76.4);
        setBasis(r, QStringLiteral("decode"));
        QCOMPARE(rateBasisOf(r), RateBasis::Decode);
        const ScoreBreakdown b = score(r);
        QVERIFY(!b.total);
        QVERIFY(!b.subScores.contains(QStringLiteral("llm")));
        QVERIFY(b.subScores.contains(QStringLiteral("classify")));   // the image groups keep their sub-scores
        QVERIFY(b.subScores.contains(QStringLiteral("detect")));
        QCOMPARE(b.subScores.value(QStringLiteral("classify")), 1213.0);
        QVERIFY2(scoreNote(r).contains(QLatin1String("isn't set yet")), qPrintable(scoreNote(r)));
    }

    void anUnknownBasisFailsClosed()
    {
        for (const char *basis : {"Decode", "decode ", "tokens", ""}) {
            TestResult r = withRates(1000, 500, 76.4);
            setBasis(r, QString::fromLatin1(basis));
            QCOMPARE(rateBasisOf(r), RateBasis::Unknown);
            const ScoreBreakdown b = score(r);
            QVERIFY2(!b.total, basis);
            QVERIFY2(!b.subScores.contains(QStringLiteral("llm")), basis);
            QVERIFY2(!scoreNote(r).isEmpty(), basis);
            // The same with an anchor set: unknown is unknown.
            const ScoreBreakdown b2 = scoreWithDecodeAnchor(r, 57.0);
            QVERIFY2(!b2.total && !b2.subScores.contains(QStringLiteral("llm")), basis);
        }
        // A basis that is a number rather than text.
        TestResult n = withRates(1000, 500, 76.4);
        n.metrics.append({QStringLiteral("llm.rate_basis"), {}, QString(), 1.0, QString(), Direction::Neutral, false});
        QCOMPARE(rateBasisOf(n), RateBasis::Unknown);
        QVERIFY(!score(n).total);
    }

    void aDecodeResultEqualToTheDecodeAnchorGivesOneThousandOnLlm()
    {
        // With a decode anchor set (57 tok/s, the seam: the real one isn't set yet).
        TestResult r = withRates(824.150456, 445.047930, 57.0);
        setBasis(r, QStringLiteral("decode"));
        const ScoreBreakdown b = scoreWithDecodeAnchor(r, 57.0);
        QCOMPARE(b.subScores.value(QStringLiteral("llm")), 1000.0);
        QVERIFY(b.total);
        QCOMPARE(*b.total, 1000.0);
        // The window anchor isn't what a decode result is scored against: against it, 57 tok/s would be above 1000.
        TestResult w = withRates(824.150456, 445.047930, 57.0);
        QCOMPARE(score(w).subScores.value(QStringLiteral("llm")), 1135.0);
        // Another rate, scored against the decode anchor.
        TestResult o = withRates(1000, 500, 60.0);
        setBasis(o, QStringLiteral("decode"));
        const ScoreBreakdown bo = scoreWithDecodeAnchor(o, 57.0);
        QCOMPARE(bo.subScores.value(QStringLiteral("llm")), 1053.0);
        QCOMPARE(*bo.total, 1128.0);
        // A Partial decode result keeps its sub-scores and has no total, as any other.
        o.status = Status::Partial;
        QVERIFY(!scoreWithDecodeAnchor(o, 57.0).total);
        // A decode rate that isn't a positive number drops the LLM group (the anchor path's own rule).
        TestResult z = withRates(1000, 500, 0.0);
        setBasis(z, QStringLiteral("decode"));
        QVERIFY(!scoreWithDecodeAnchor(z, 57.0).subScores.contains(QStringLiteral("llm")));
        QVERIFY(!scoreWithDecodeAnchor(z, 57.0).total);
    }

    void elasticities()
    {
        // Doubling any one workload adds its equal-third weight in octaves.
        TestResult r = atAnchors();
        setMetric(r, "classify.imgs", 2.0);
        QCOMPARE(*score(r).total, std::round(1000 * std::pow(2.0, 1.0 / 3.0)));

        r = atAnchors();
        setMetric(r, "detect.imgs", 2.0);
        QCOMPARE(*score(r).total, std::round(1000 * std::pow(2.0, 1.0 / 3.0)));

        r = atAnchors();
        setMetric(r, "llm.tps", 2.0);
        QCOMPARE(*score(r).total, std::round(1000 * std::pow(2.0, 1.0 / 3.0)));

        // llm.ttft is reported, not scored (N7): changing it changes nothing.
        r = atAnchors();
        r.metrics.append({QStringLiteral("llm.ttft"), QStringLiteral("llm"), QStringLiteral("Time to first token"), 40.0,
                          QStringLiteral("ms"), Direction::LowerIsBetter, false});
        QCOMPARE(*score(r).total, 1000.0);
        for (Metric &m : r.metrics)
            if (m.key == QLatin1StringView("llm.ttft"))
                m.value = 20.0;   // halved
        QCOMPARE(*score(r).total, 1000.0);
    }

    void missingMetricDropsTotalButKeepsOthers()
    {
        TestResult r = atAnchors();
        r.metrics.removeIf([](const Metric &m) { return m.key == QLatin1StringView("detect.imgs"); });
        const ScoreBreakdown b = score(r);
        QVERIFY(!b.total);
        QVERIFY(!b.subScores.contains(QStringLiteral("detect")));
        QCOMPARE(b.subScores.value(QStringLiteral("classify")), 1000.0);
        QCOMPARE(b.subScores.value(QStringLiteral("llm")), 1000.0);
    }

    void partialKeepsSubScoresNotTotal()
    {
        TestResult r = atAnchors();
        r.status = Status::Partial;
        const ScoreBreakdown b = score(r);
        QVERIFY(!b.total);
        QCOMPARE(b.subScores.size(), 3);

        // A failed sub-test drops only its own sub-score.
        r = atAnchors();
        r.status = Status::Partial;
        for (SubResult &s : r.subResults)
            if (s.id == QLatin1StringView("detect"))
                s.status = Status::Error;
        const ScoreBreakdown bp = score(r);
        QVERIFY(!bp.total);
        QVERIFY(!bp.subScores.contains(QStringLiteral("detect")));
        QCOMPARE(bp.subScores.value(QStringLiteral("classify")), 1000.0);
        QCOMPARE(bp.subScores.value(QStringLiteral("llm")), 1000.0);
        QCOMPARE(bp.subScores.size(), 2);
    }

    // --- formula v2 (Phase 4d §15.4): the four approved anchors, then the maths with others ---
    void v2ShippedAnchorsAreTheApprovedValues()
    {
        const sb::npu::formula_v2::Anchors a = sb::npu::formula_v2::anchors();
        QCOMPARE(a.classify, 1350.65);
        QCOMPARE(a.detect, 493.71);
        QCOMPARE(a.llmWindow, 50.172);
        QCOMPARE(a.llmDecode, 55.947);
        // Window basis: at the anchors, 1000 everywhere; classify at twice its anchor is 2000 and the total 1000 x 2^(1/3).
        TestResult w = withRates(1350.65, 493.71, 50.172);
        QCOMPARE(*sb::npu::formula_v2::score(w).total, 1000.0);
        QVERIFY(sb::npu::formula_v2::scoreNote(w).isEmpty());
        TestResult w2 = withRates(2701.3, 493.71, 50.172);
        const ScoreBreakdown b2 = sb::npu::formula_v2::score(w2);
        QCOMPARE(b2.subScores.value(QStringLiteral("classify")), 2000.0);
        QCOMPARE(b2.subScores.value(QStringLiteral("llm")), 1000.0);
        QCOMPARE(*b2.total, 1260.0);
        // Decode basis: the LLM is scored against the decode anchor (55.947 tok/s is 1000; the window anchor would say 1115).
        TestResult d = withRates(1350.65, 493.71, 55.947);
        setBasis(d, QStringLiteral("decode"));
        const ScoreBreakdown bd = sb::npu::formula_v2::score(d);
        QCOMPARE(bd.subScores.value(QStringLiteral("llm")), 1000.0);
        QCOMPARE(*bd.total, 1000.0);
    }

    void v2WithTestAnchorsScoresAThousandAtThem()
    {
        const sb::npu::formula_v2::Anchors a{1000, 500, 60, 75};
        TestResult w = withRates(1000, 500, 60);   // no llm.rate_basis = window
        const ScoreBreakdown b = sb::npu::formula_v2::scoreWithAnchors(w, a);
        QVERIFY(b.total);
        QCOMPARE(*b.total, 1000.0);
        QVERIFY(sb::npu::formula_v2::scoreNoteWithAnchors(w, a).isEmpty());
        // A decode-basis result is scored against the decode anchor, not the window one.
        TestResult d = withRates(1000, 500, 75);
        setBasis(d, QStringLiteral("decode"));
        QCOMPARE(*sb::npu::formula_v2::scoreWithAnchors(d, a).total, 1000.0);
        // One anchor still unset: that group has no sub-score and there is no total.
        const sb::npu::formula_v2::Anchors half{1000, 500, 60, 0};
        const ScoreBreakdown bd = sb::npu::formula_v2::scoreWithAnchors(d, half);
        QVERIFY(!bd.total);
        QVERIFY(!bd.subScores.contains(QStringLiteral("llm")));
        QVERIFY(bd.subScores.contains(QStringLiteral("classify")));
        // An unknown basis is never guessed at.
        TestResult u = withRates(1000, 500, 60);
        setBasis(u, QStringLiteral("something"));
        QVERIFY(!sb::npu::formula_v2::scoreWithAnchors(u, a).total);
    }

    void v1KeepsScoringVersionOneResults()
    {
        // The v1 anchors are untouched: a result at them is still 1000 through formula v1.
        QCOMPARE(*score(atAnchors()).total, 1000.0);
    }
};

QTEST_GUILESS_MAIN(TestNpuFormula)
#include "tst_npu_formula.moc"
