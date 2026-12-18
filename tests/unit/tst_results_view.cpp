// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/busy_monitor.h"
#include "core/results_view.h"

#include <QTest>

using namespace sb;

namespace {

TestResult scored(const QString &id, double score)
{
    TestResult t;
    t.testId = id;
    t.status = Status::Ok;
    t.score = score;
    t.testVersion = 2;
    t.formulaVersion = 1;
    return t;
}
TestResult unscored(const QString &id, Status s)
{
    TestResult t;
    t.testId = id;
    t.status = s;
    return t;
}
const auto counts = [](const QString &id) { return id != QLatin1String("battery"); };
const auto noSample = [](const TestResult &) { return false; };

RingModel ring(const QVector<TestResult> &tests, std::optional<double> overall = std::nullopt, const QStringList &expected = {})
{
    if (!overall) {
        double sum = 0;
        for (const TestResult &t : tests)
            if (t.score && counts(t.testId))
                sum += *t.score;
        overall = sum;
    }
    return computeRing(tests, overall, counts, expected, noSample);
}

double total(const RingModel &r)
{
    double s = 0;
    for (const RingArc &a : r.arcs)
        s += a.sweep;
    return s + 3.0 * std::max<qsizetype>(0, r.arcs.size() - 1);
}

RunRecord run(const QString &machine, qint64 daysAgo, const QVector<TestResult> &tests, double busyLoad = -1)
{
    RunRecord r;
    r.uuid = QUuid::createUuid();
    r.startedAt = QDateTime::fromSecsSinceEpoch(1'800'000'000 - daysAgo * 86400, QTimeZone::UTC);
    r.system.machineLabel = machine;
    r.tests = tests;
    if (busyLoad >= 0) {
        BusyReading b;
        b.haveCpu = true;
        b.cpuPercent = busyLoad;
        r.system.data = withBusyRecord({}, b, busyLoad >= kBusyLevelPercent, false, false);
    }
    return r;
}

// Hands out runs newest first, as the lookup asks for them.
std::function<std::optional<RunRecord>()> feed(QVector<RunRecord> earlier)
{
    auto list = std::make_shared<QVector<RunRecord>>(earlier);
    auto at = std::make_shared<int>(0);
    return [list, at]() -> std::optional<RunRecord> { return *at < list->size() ? std::optional<RunRecord>((*list)[(*at)++]) : std::nullopt; };
}

} // namespace

class TestResultsView : public QObject
{
    Q_OBJECT

private slots:
    // ---- §5 table, one test each ----
    void allScoredIs270DegreesWithGaps()
    {
        const RingModel r = ring({scored("cpu", 1284), scored("ram", 612), scored("storage", 938), scored("gpu", 1206)});
        QCOMPARE(r.kind, RingModel::Kind::Scored);
        QCOMPARE(r.arcs.size(), 4);
        QCOMPARE(r.filledSweep, 270.0);
        QVERIFY(qFuzzyCompare(total(r), 270.0));
        QCOMPARE(r.arcs[1].start, r.arcs[0].sweep + 3.0);  // 3 degree gaps, in run order
        QCOMPARE(r.arcs[0].testId, QString("cpu"));
        QVERIFY(qFuzzyCompare(r.arcs[0].share, 1284.0 / 4040.0));
        QCOMPARE(r.scored, 4);
        QCOMPARE(r.expected, 4);
    }

    void oneTestIsOneArcWithNoGaps()
    {
        const RingModel r = ring({scored("cpu", 1284)});
        QCOMPARE(r.arcs.size(), 1);
        QCOMPARE(r.arcs[0].sweep, 270.0);
        QCOMPARE(r.arcs[0].share, 1.0);
    }

    void aTestNotAvailableHereHasNoArcAndIsNotCounted()
    {
        const RingModel r = ring({scored("cpu", 1000), unscored("npu", Status::NotAvailable), scored("ram", 500)});
        QCOMPARE(r.arcs.size(), 2);
        QCOMPARE(r.expected, 2);  // "2 of 2 tests"
        QCOMPARE(r.filledSweep, 270.0);
    }

    void failedStoppedTimedOutAndNotRunLeaveTheRingEmptyForThatPart()
    {
        for (const Status s : {Status::Error, Status::Cancelled, Status::TimedOut, Status::NotRun, Status::Interrupted}) {
            const RingModel r = ring({scored("cpu", 1000), scored("ram", 500), unscored("storage", s), unscored("gpu", s)});
            QCOMPARE(r.arcs.size(), 2);
            QCOMPARE(r.expected, 4);
            QCOMPARE(r.filledSweep, 135.0);  // 270 x 2 / 4
            QVERIFY(qFuzzyCompare(total(r), 135.0));
            // The arcs inside are still shares.
            QVERIFY(qFuzzyCompare(r.arcs[0].share, 1000.0 / 1500.0));
        }
    }

    void aRunStillGoingUsesWhatItPlanned()
    {
        const RingModel r = ring({scored("cpu", 1000)}, std::nullopt, {"cpu", "ram", "storage", "gpu"});
        QCOMPARE(r.expected, 4);
        QCOMPARE(r.filledSweep, 67.5);
    }

    void nothingScored()
    {
        const RingModel r = ring({unscored("cpu", Status::Error), unscored("ram", Status::NotAvailable)}, 0.0);
        QCOMPARE(r.kind, RingModel::Kind::Nothing);
        QVERIFY(r.arcs.isEmpty());
        QCOMPARE(ringDescription(r, "—", {}, {}), QString("No test gave a score"));
        QCOMPARE(ring({}).kind, RingModel::Kind::Nothing);
    }

    void aBatteryRunHasAnEmptyTrack()
    {
        const RingModel r = ring({scored("battery", 900)}, std::nullopt);
        QCOMPARE(r.kind, RingModel::Kind::Battery);
        QVERIFY(r.arcs.isEmpty());
        QVERIFY(ringDescription(r, "—", {}, {}).contains("isn't part of the overall score"));
    }

    void aVerySmallShareIsNeverUnderThreeDegreesAndTheExtraComesFromTheLargest()
    {
        const RingModel r = ring({scored("cpu", 5000), scored("storage", 4), scored("ram", 2000)});
        QCOMPARE(r.arcs.size(), 3);
        QVERIFY(r.arcs[1].sweep >= 3.0);
        QCOMPARE(r.arcs[1].sweep, 3.0);
        QVERIFY(qFuzzyCompare(total(r), 270.0));
        QVERIFY(r.arcs[0].sweep > r.arcs[2].sweep);
        QVERIFY(r.arcs[1].share < 0.001);  // the true number is kept in the share
    }

    void aScoreOfZeroGetsNoArc()
    {
        const RingModel r = ring({scored("cpu", 1000), scored("ram", 0)});
        QCOMPARE(r.arcs.size(), 1);
        QCOMPARE(r.scored, 2);
        QCOMPARE(r.filledSweep, 270.0);
    }

    void thePlaceholderArcIsMarked()
    {
        const RingModel r = computeRing({scored("cpu", 1000), scored("ai", 772)}, 1772.0, counts, {},
                                        [](const TestResult &t) { return t.testId == QLatin1String("ai"); });
        QVERIFY(!r.arcs[0].sample);
        QVERIFY(r.arcs[1].sample);
    }

    // ---- the guard (EC-P8, silently wrong result) ----
    void arcsThatDontAddUpToTheStoredOverallAreOneNeutralArc()
    {
        // An older run summed without a test that counts today, or a formula that moved.
        const RingModel r = computeRing({scored("cpu", 1000), scored("ram", 500)}, 2271.0, counts, {}, noSample);
        QVERIFY(r.neutral);
        QCOMPARE(r.arcs.size(), 1);
        QCOMPARE(r.arcs[0].testId, QString());
        QCOMPARE(r.arcs[0].sweep, 270.0);
        QVERIFY(!ringDescription(r, "2,271", [](const QString &) { return QString("x"); }, [](const RingArc &) { return QString(); }).contains("%"));
    }

    void withinAHalfPointTheGuardPasses()
    {
        QVERIFY(!computeRing({scored("cpu", 1000), scored("ram", 500)}, 1500.4, counts, {}, noSample).neutral);
        QVERIFY(computeRing({scored("cpu", 1000), scored("ram", 500)}, 1500.6, counts, {}, noSample).neutral);
    }

    void textEquivalentNamesEveryShare()
    {
        const RingModel r = ring({scored("cpu", 3000), scored("ram", 1000)});
        const QString text = ringDescription(r, "4,000", [](const QString &id) { return id.toUpper(); },
                                             [](const RingArc &a) { return QString::number(int(a.score)); });
        QCOMPARE(text, QString("Overall score 4,000, from 2 of 2 tests. CPU 3000, 75%. RAM 1000, 25%."));
        const QString one = ringDescription(ring({scored("cpu", 3000)}), "3,000", [](const QString &id) { return id.toUpper(); },
                                            [](const RingArc &a) { return QString::number(int(a.score)); });
        QCOMPARE(one, QString("Overall score 3,000, from 1 of 1 test. CPU 3000, 100%."));
    }

    // ---- change since the previous run (§8 item 9) ----
    void firstResultWhenNothingEarlierMatches()
    {
        const RunRecord now = run("pc", 0, {scored("cpu", 1000)});
        QCOMPARE(changeSince(now.tests[0], now, feed({})).text, QString("First result"));
        QCOMPARE(changeSince(now.tests[0], now, feed({})).kind, ChangeSince::Kind::First);
    }

    void underThreePercentIsGray()
    {
        const RunRecord now = run("pc", 0, {scored("cpu", 1020)});
        const ChangeSince c = changeSince(now.tests[0], now, feed({run("pc", 1, {scored("cpu", 1000)})}));
        QCOMPARE(c.kind, ChangeSince::Kind::Gray);
        QCOMPARE(c.text, QString("+2% vs last"));
    }

    void threePercentOrMoreIsGreenOrRedWithASign()
    {
        const RunRecord now = run("pc", 0, {scored("cpu", 1060), scored("ram", 900)});
        const auto earlier = QVector<RunRecord>{run("pc", 1, {scored("cpu", 1000), scored("ram", 1000)})};
        QCOMPARE(changeSince(now.tests[0], now, feed(earlier)).kind, ChangeSince::Kind::Up);
        QCOMPARE(changeSince(now.tests[0], now, feed(earlier)).text, QString("+6% vs last"));
        const ChangeSince down = changeSince(now.tests[1], now, feed(earlier));
        QCOMPARE(down.kind, ChangeSince::Kind::Down);
        QCOMPARE(down.text, QString(QChar(0x2212)) + "10% vs last");
        // 3.0% exactly is already green.
        const RunRecord edge = run("pc", 0, {scored("cpu", 1030)});
        QCOMPARE(changeSince(edge.tests[0], edge, feed(earlier)).kind, ChangeSince::Kind::Up);
        const RunRecord edge2 = run("pc", 0, {scored("cpu", 1029)});
        QCOMPARE(changeSince(edge2.tests[0], edge2, feed(earlier)).kind, ChangeSince::Kind::Gray);
    }

    void grayWhenEitherRunStartedBusy()
    {
        const auto earlierQuiet = QVector<RunRecord>{run("pc", 1, {scored("cpu", 1000)}, 4)};
        const auto earlierBusy = QVector<RunRecord>{run("pc", 1, {scored("cpu", 1000)}, 31)};
        const RunRecord nowQuiet = run("pc", 0, {scored("cpu", 1200)}, 4);
        const RunRecord nowBusy = run("pc", 0, {scored("cpu", 1200)}, 31);
        QCOMPARE(changeSince(nowQuiet.tests[0], nowQuiet, feed(earlierQuiet)).kind, ChangeSince::Kind::Up);
        QCOMPARE(changeSince(nowBusy.tests[0], nowBusy, feed(earlierQuiet)).kind, ChangeSince::Kind::Gray);
        QCOMPARE(changeSince(nowQuiet.tests[0], nowQuiet, feed(earlierBusy)).kind, ChangeSince::Kind::Gray);
        QCOMPARE(changeSince(nowQuiet.tests[0], nowQuiet, feed(earlierBusy)).text, QString("+20% vs last"));  // still says the number
        // An older run with no record says nothing: not busy.
        const auto earlierOld = QVector<RunRecord>{run("pc", 1, {scored("cpu", 1000)})};
        QCOMPARE(changeSince(nowQuiet.tests[0], nowQuiet, feed(earlierOld)).kind, ChangeSince::Kind::Up);
    }

    void onlyTheSameMachineVersionsAndOptionsCount()
    {
        const RunRecord now = run("pc", 0, {scored("cpu", 1100)});
        TestResult otherVersion = scored("cpu", 1000);
        otherVersion.testVersion = 1;
        TestResult otherFormula = scored("cpu", 1000);
        otherFormula.formulaVersion = 0;
        TestResult otherOptions = scored("cpu", 1000);
        otherOptions.options.insert("drive", "D:");
        TestResult stopped = unscored("cpu", Status::Cancelled);
        const QVector<RunRecord> notMatching{run("other pc", 1, {scored("cpu", 1000)}), run("pc", 2, {otherVersion}),
                                             run("pc", 3, {otherFormula}), run("pc", 4, {otherOptions}), run("pc", 5, {stopped}),
                                             run("pc", 6, {scored("ram", 1000)})};
        QCOMPARE(changeSince(now.tests[0], now, feed(notMatching)).kind, ChangeSince::Kind::First);
        // The newest one that does match is used, past the ones that don't.
        QVector<RunRecord> mixed = notMatching;
        mixed.insert(3, run("pc", 3, {scored("cpu", 1050)}));
        QCOMPARE(changeSince(now.tests[0], now, feed(mixed)).text, QString("+5% vs last"));
    }

    void aRunNeverComparesToItselfOrALaterOne()
    {
        const RunRecord now = run("pc", 5, {scored("cpu", 1100)});
        QCOMPARE(changeSince(now.tests[0], now, feed({now, run("pc", 1, {scored("cpu", 500)})})).kind, ChangeSince::Kind::First);
    }

    // Only a test that ended Ok is compared, on both sides.
    void aPartialResultOnEitherSideShowsNothingOrIsSkipped()
    {
        TestResult partial = scored("cpu", 1100);
        partial.status = Status::Partial;
        const RunRecord nowPartial = run("pc", 0, {partial});
        const auto okEarlier = QVector<RunRecord>{run("pc", 1, {scored("cpu", 1000)})};
        QCOMPARE(changeSince(nowPartial.tests[0], nowPartial, feed(okEarlier)).kind, ChangeSince::Kind::None);
        QVERIFY(changeSince(nowPartial.tests[0], nowPartial, feed(okEarlier)).text.isEmpty());  // not "First result" either

        const RunRecord nowOk = run("pc", 0, {scored("cpu", 1100)});
        TestResult earlierPartial = scored("cpu", 500);
        earlierPartial.status = Status::Partial;
        // A Partial earlier run is not compared; the next older Ok one is.
        const auto both = QVector<RunRecord>{run("pc", 1, {earlierPartial}), run("pc", 2, {scored("cpu", 1000)})};
        QCOMPARE(changeSince(nowOk.tests[0], nowOk, feed(both)).text, QString("+10% vs last"));
        // With nothing but a Partial before it, there is no earlier result to compare with.
        QCOMPARE(changeSince(nowOk.tests[0], nowOk, feed({run("pc", 1, {earlierPartial})})).kind, ChangeSince::Kind::First);
    }

    void aTestWithoutAScoreSaysNothing()
    {
        const RunRecord now = run("pc", 0, {unscored("cpu", Status::Error)});
        QCOMPARE(changeSince(now.tests[0], now, feed({run("pc", 1, {scored("cpu", 1000)})})).kind, ChangeSince::Kind::None);
    }

    void theLookupStopsAfterTheLimit()
    {
        const RunRecord now = run("pc", 0, {scored("cpu", 1100)});
        QVector<RunRecord> many;
        for (int i = 1; i <= 50; ++i)
            many.append(run("other", i, {}));
        many.append(run("pc", 60, {scored("cpu", 1000)}));
        QCOMPARE(changeSince(now.tests[0], now, feed(many), 40).kind, ChangeSince::Kind::First);
    }

    void wording()
    {
        QCOMPARE(signedPercent(0.4), QString("0%"));
        QCOMPARE(signedPercent(2.4), QString("+2%"));
        QCOMPARE(signedPercent(-0.9), QString(QChar(0x2212)) + "1%");
        QCOMPARE(durationWords(0), QString());
        QCOMPARE(durationWords(45), QString("45 seconds"));
        QCOMPARE(durationWords(60), QString("1 minute"));
        QCOMPARE(durationWords(22 * 60 + 10), QString("22 minutes"));
    }
};

QTEST_APPLESS_MAIN(TestResultsView)
#include "tst_results_view.moc"
