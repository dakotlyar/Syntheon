// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/models/history_model.h"
#include "storage/database.h"
#include "storage/run_repository.h"

#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

using namespace sb;

namespace {

TestResult scored(const QString &id, double score, int testV = 2, int formulaV = 1, Status status = Status::Ok)
{
    TestResult t;
    t.testId = id;
    t.status = status;
    t.testVersion = testV;
    t.formulaVersion = formulaV;
    if (status == Status::Ok || status == Status::Partial)
        t.score = score;
    return t;
}

RunRepository::RunSummary summary(RunStatus status, const QVector<TestResult> &tests, std::optional<double> overall)
{
    RunRepository::RunSummary s;
    s.status = status;
    s.overall = overall;
    for (const TestResult &t : tests) {
        s.testIds.append(t.testId);
        s.tests.append({t.testId, t.status, t.score, t.testVersion, t.formulaVersion});
    }
    return s;
}

const auto versions = [](const QString &) { return std::pair{2, 1}; };
const auto counts = [](const QString &id) { return id != QLatin1String("battery"); };

} // namespace

// The History list reads each run's test scores in the same query (one read-only column set), so the bar and its markers
// need no second trip to the database.
class TestHistoryScores : public QObject
{
    Q_OBJECT

private slots:
    void listRunsCarriesEachTestsScoreStatusAndVersions()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("syntheon.db"));
        QVERIFY(Database::migrate(path).ok());
        Database::ScopedConnection c(path, QStringLiteral("t"));
        RunRepository repo(c.db());
        RunRecord r;
        r.uuid = QUuid::createUuid();
        r.status = RunStatus::Completed;
        r.startedAt = QDateTime::currentDateTimeUtc();
        r.tests = {scored("cpu", 1284, 3, 2), scored("ram", 612), scored("storage", 0, 2, 1, Status::Error)};
        r.overall = 1896.0;
        QVERIFY(repo.saveRun(r));
        const auto list = repo.listRuns(0, 10);
        QCOMPARE(list.size(), 1);
        QCOMPARE(list[0].testIds, (QStringList{"cpu", "ram", "storage"}));  // unchanged
        QCOMPARE(list[0].tests.size(), 3);
        QCOMPARE(list[0].tests[0].testId, QString("cpu"));
        QCOMPARE(*list[0].tests[0].score, 1284.0);
        QCOMPARE(list[0].tests[0].testVersion, 3);
        QCOMPARE(list[0].tests[0].formulaVersion, 2);
        QVERIFY(!list[0].tests[2].score.has_value());
        QCOMPARE(list[0].tests[2].status, Status::Error);
        // A status this build doesn't know is an Error here, as when a whole result is loaded, never a quiet Ok.
        QSqlQuery q(c.db());
        QVERIFY(q.exec(QStringLiteral("UPDATE test_results SET status = 'from-the-future' WHERE test_id = 'ram'")));
        QCOMPARE(repo.listRuns(0, 10)[0].tests[1].status, Status::Error);
    }

    void aPlainRunSaysHowManyTests()
    {
        const auto n = HistoryModel::describe(summary(RunStatus::Completed, {scored("cpu", 1), scored("ram", 1)}, 2), versions, counts);
        QCOMPARE(n.text, QString("2 tests"));
        QVERIFY(n.flag.isEmpty());
        QVERIFY(!n.battery);
        QCOMPARE(HistoryModel::describe(summary(RunStatus::Completed, {scored("cpu", 1)}, 1), versions, counts).text, QString("1 test"));
    }

    void aStoppedRunIsPartialWithHowManyFinished()
    {
        const auto s = summary(RunStatus::Stopped,
                               {scored("cpu", 1), scored("ram", 1), scored("storage", 0, 2, 1, Status::Error), scored("gpu", 0, 2, 1, Status::Cancelled),
                                scored("npu", 0, 2, 1, Status::NotAvailable)},
                               2);
        const auto n = HistoryModel::describe(s, versions, counts);
        QCOMPARE(n.flag, QString("Stopped"));
        QCOMPARE(n.text, QString("2 of 4 tests"));  // the N/A one isn't counted
        QCOMPARE(n.tone, QString("warn"));
    }

    void anInterruptedRunWithNothingScoredSaysSyntheonClosed()
    {
        const auto n = HistoryModel::describe(summary(RunStatus::Interrupted, {scored("cpu", 0, 2, 1, Status::Interrupted)}, std::nullopt), versions, counts);
        QCOMPARE(n.text, QString("Syntheon closed during this run"));
        QCOMPARE(n.tone, QString("bad"));
        // With a score it's a partial run instead.
        const auto p = HistoryModel::describe(summary(RunStatus::Interrupted, {scored("cpu", 1), scored("ram", 0, 2, 1, Status::Interrupted)}, 1), versions, counts);
        QCOMPARE(p.flag, QString("Partial"));
        QCOMPARE(p.text, QString("1 of 2 tests"));
    }

    void aBatteryRunHasNoBar()
    {
        auto s = summary(RunStatus::Completed, {scored("battery", 900, 0, 0)}, std::nullopt);
        s.kind = RunKind::Exclusive;
        const auto n = HistoryModel::describe(s, versions, counts);
        QVERIFY(n.battery);
        QCOMPARE(n.flag, QString("Battery"));
        QCOMPARE(n.text, QString("Ran until the battery was empty"));
    }

    void scoringChangedWhenAVersionDiffersFromThisBuild()
    {
        const auto old = HistoryModel::describe(summary(RunStatus::Completed, {scored("cpu", 1, 1, 1), scored("ram", 1)}, 2), versions, counts);
        QCOMPARE(old.flag, QString("Older scoring"));
        const auto oldFormula = HistoryModel::describe(summary(RunStatus::Completed, {scored("cpu", 1, 2, 0)}, 1), versions, counts);
        QCOMPARE(oldFormula.flag, QString("Older scoring"));
        // A placeholder (version 0 in this build) or a test with no stored version is never "older".
        const auto stub = HistoryModel::describe(summary(RunStatus::Completed, {scored("ai", 772, 0, 0)}, 772),
                                                 [](const QString &) { return std::pair{0, 0}; }, counts);
        QVERIFY(stub.flag.isEmpty());
        // An unscored test's old version doesn't matter: nothing there to compare.
        const auto errored = HistoryModel::describe(summary(RunStatus::Completed, {scored("cpu", 1), scored("ram", 0, 1, 1, Status::Error)}, 1), versions, counts);
        QVERIFY(errored.flag.isEmpty());
    }

    // A stopped or closed Battery run says so; only one that ran to the end says it ran until the battery was empty.
    void aStoppedOrClosedBatteryRunSaysSo()
    {
        auto stopped = summary(RunStatus::Stopped, {scored("battery", 0, 0, 0, Status::Cancelled)}, std::nullopt);
        stopped.kind = RunKind::Exclusive;
        const auto s = HistoryModel::describe(stopped, versions, counts);
        QVERIFY(!s.battery);
        QCOMPARE(s.flag, QString("Stopped"));
        QCOMPARE(s.text, QString("Battery run stopped"));
        auto closed = summary(RunStatus::Interrupted, {scored("battery", 0, 0, 0, Status::Interrupted)}, std::nullopt);
        closed.kind = RunKind::Exclusive;
        const auto c = HistoryModel::describe(closed, versions, counts);
        QVERIFY(!c.battery);
        QCOMPARE(c.text, QString("Syntheon closed during this run"));
        QCOMPARE(c.tone, QString("bad"));
    }

    // A finished run with no overall says why in words.
    void aRunWithNoScoreSaysSo()
    {
        const auto n = HistoryModel::describe(
            summary(RunStatus::Completed, {scored("cpu", 0, 2, 1, Status::Error), scored("ram", 0, 2, 1, Status::NotAvailable)}, std::nullopt), versions, counts);
        QCOMPARE(n.text, QString("No test gave a score"));
        QCOMPARE(n.tone, QString("warn"));
    }

    void aRecoveredRunIsMarked()
    {
        QCOMPARE(HistoryModel::describe(summary(RunStatus::Recovered, {scored("cpu", 1)}, 1), versions, counts).flag, QString("Recovered"));
    }
};

QTEST_GUILESS_MAIN(TestHistoryScores)
#include "tst_history_scores.moc"
