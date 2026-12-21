// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/log_line.h"
#include "core/result.h"

#include <QByteArray>
#include <QSqlDatabase>
#include <QString>
#include <QUuid>
#include <QVector>

#include <optional>

namespace sb {

// Reads and writes runs on one connection (the caller's thread's). A run is
// written as it goes (P9): insertRun() with status 'running', one
// insertTestResult() per finished test (its own transaction), then
// finishRun(). load() returns the full RunRecord.
class RunRepository
{
public:
    explicit RunRepository(QSqlDatabase db) : m_db(std::move(db)) {}

    // Inserts the runs row (record.tests are ignored). Returns its id.
    std::optional<qint64> insertRun(const RunRecord &record);
    // One transaction: the test_results row plus its sub-results, metrics and
    // series. Replaces the test's existing row in that run, if any (the
    // placeholder written at run start).
    bool insertTestResult(qint64 runId, int position, const TestResult &result);
    bool finishRun(qint64 runId, RunStatus status, const QDateTime &finishedAt, std::optional<double> overall);
    // insertRun + every test + finishRun, in one transaction (fixtures, imports).
    std::optional<qint64> saveRun(const RunRecord &record);

    std::optional<qint64> runId(const QUuid &uuid);
    // The newest run, and the newest run that has a usable Battery result on
    // or before `onOrBefore` (N4: the Detail Battery tab for an older run
    // shows the Battery result of its time).
    // One History row: enough to list a run without loading its results.
    struct RunSummary {
        QUuid uuid;
        QDateTime startedAt;
        QString machineLabel;
        RunKind kind = RunKind::Standard;
        RunStatus status = RunStatus::Completed;
        std::optional<double> overall;
        QStringList testIds;                  // in run order
        // The same tests with what the History bar and its markers need (read-only columns of test_results).
        struct TestScore {
            QString testId;
            Status status = Status::Ok;
            std::optional<double> score;
            int testVersion = 0, formulaVersion = 0;
            bool partialSelection = false;  // only some sub-tests ran (-s): sub-scores, no total
        };
        QVector<TestScore> tests;             // in run order
        std::optional<double> batteryMinutes; // a Battery run's runtime
        QString batteryProfile;               // "mixed"
    };
    // Newest first; `offset`/`limit` page through a long history (§7: 200 a page).
    QVector<RunSummary> listRuns(int offset, int limit);
    std::optional<QUuid> latestRun();
    std::optional<QUuid> latestBatteryRun(const QDateTime &onOrBefore);
    std::optional<RunRecord> load(const QUuid &uuid);
    int runCount();

    bool appendLog(qint64 runId, const QVector<LogLine> &lines);
    QVector<LogLine> loadLog(qint64 runId);

    bool addCheckpoint(qint64 runId, const QString &testId, int seq, const QByteArray &payload);
    bool addScratchPath(qint64 runId, const QString &path);
    bool removeScratchPath(qint64 runId, const QString &path);

    // Recovery (§3): runs left in a status, a test's checkpoints in seq order,
    // the run's last sign of life (latest checkpoint or log line).
    QVector<QUuid> runsWithStatus(RunStatus status);
    // Replaced test rows, log lines and the final run status in ONE
    // transaction, so a recovery cut short leaves the run exactly as it was.
    bool finalizeRun(qint64 runId, const QVector<std::pair<int, TestResult>> &results, const QVector<LogLine> &log,
                     RunStatus status, const QDateTime &finishedAt, std::optional<double> overall);
    QVector<QByteArray> loadCheckpoints(qint64 runId, const QString &testId);
    QDateTime lastActivity(qint64 runId);

    struct ScratchPath {
        qint64 id = 0;
        QUuid runUuid;
        QString path;
    };
    // Scratch folders still registered for runs that aren't running (F5).
    QVector<ScratchPath> scratchPathsOfFinishedRuns();
    bool deleteScratchPathRow(qint64 id);

    // Clear history: DELETE FROM runs (cascades to everything), then VACUUM.
    bool clearHistory();
    // One run's rows, in one statement (the rest cascades). Only rows: never a file named by one.
    // False if there was no such run or it failed (lastError() is empty for "no such run").
    bool deleteRun(const QUuid &uuid);

    QString lastError() const { return m_error; }

    // UTC ISO-8601 with milliseconds, the stored time format.
    static QString formatTime(const QDateTime &t);
    static QDateTime parseTime(const QString &s);
    // Series points as packed little-endian float64 (x, y) pairs.
    static QByteArray packPoints(const QVector<QPointF> &points);
    static QVector<QPointF> unpackPoints(const QByteArray &blob);

private:
    bool insertTestResultRows(qint64 runId, int position, const TestResult &result);
    bool fail(const QString &context, const QString &error);

    QSqlDatabase m_db;
    QString m_error;
};

} // namespace sb
