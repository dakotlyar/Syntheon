// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/result.h"

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

namespace sb {

// The measured windows behind one metric, before the test took its median
// (`--raw`). Kept in memory for the command line's JSON; never stored.
struct RawMetric {
    QString key, unit;
    QVector<double> windows;
};

// Result file, schema 1.0 (docs/schema/syntheon-result-1.0.schema.json). Qt Core
// only, so the command line and the window's export share it.
struct ResultJson {
    QString source = QStringLiteral("cli");  // "cli" or "gui"
    // The run as stored, plus the tests that were dropped before it started as
    // "not available". `tests` is the list to write, in run order.
    RunRecord run;
    QVector<TestResult> tests;
    std::function<QString(const QString &testId)> testName;  // "CPU"; empty = the id
    QStringList requestedTests, requestedSubtests;
    bool includeRaw = false;
    QMap<QString, QVector<RawMetric>> raw;  // by test id
    std::optional<int> exitCode;            // the command line's, none for an export
};

constexpr auto kResultSchema = "syntheon-result";
constexpr auto kResultSchemaVersion = "1.0";

QJsonObject resultToJson(const ResultJson &in);
QByteArray resultToJsonBytes(const ResultJson &in);

// A key that must never reach a result file (a serial number, a UUID, a MAC
// address). The writer drops these from the system block.
bool isSensitiveSystemKey(const QString &key);

} // namespace sb
