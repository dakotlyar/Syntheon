// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/result_json.h"

#include "core/busy_monitor.h"
#include "core/itest.h"
#include "core/redact.h"
#include "core/result_rules.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>

#include <cmath>

namespace sb {

namespace {

QJsonValue nullable(const QString &s)
{
    return s.isEmpty() ? QJsonValue() : QJsonValue(s);
}

QJsonValue number(double d)
{
    return std::isfinite(d) ? QJsonValue(d) : QJsonValue();  // no NaN or infinity in a JSON file
}

QJsonValue optNumber(const std::optional<double> &d)
{
    return d ? number(*d) : QJsonValue();
}

QString isoTime(const QDateTime &t)
{
    return t.isValid() ? t.toUTC().toString(Qt::ISODate) : QString();
}

QJsonValue timeOrNull(const QDateTime &t)
{
    return t.isValid() ? QJsonValue(isoTime(t)) : QJsonValue();
}

// One pass over every string that leaves: paths and URLs redacted (§16 rule 5).
QJsonValue redactedValue(const QJsonValue &v)
{
    switch (v.type()) {
    case QJsonValue::String: return redactPaths(v.toString());
    case QJsonValue::Array: {
        QJsonArray out;
        for (const QJsonValue &e : v.toArray())
            out.append(redactedValue(e));
        return out;
    }
    case QJsonValue::Object: {
        QJsonObject out;
        const QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it)
            out.insert(redactPaths(it.key()), redactedValue(it.value()));
        return out;
    }
    default: return v;
    }
}

// The system block with the sensitive keys removed at every depth.
QJsonValue guarded(const QJsonValue &v)
{
    if (v.isArray()) {
        QJsonArray out;
        for (const QJsonValue &e : v.toArray())
            out.append(guarded(e));
        return out;
    }
    if (!v.isObject())
        return v;
    QJsonObject out;
    const QJsonObject o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!isSensitiveSystemKey(it.key()))
            out.insert(it.key(), guarded(it.value()));
    return out;
}

QJsonValue variantToJson(const QVariant &v)
{
    if (v.typeId() == QMetaType::QStringList) {
        QJsonArray a;
        for (const QString &s : v.toStringList())
            a.append(s);
        return a;
    }
    if (v.typeId() == QMetaType::Double || v.typeId() == QMetaType::Float)
        return number(v.toDouble());
    return QJsonValue::fromVariant(v);
}

QJsonObject metricJson(const Metric &m)
{
    QJsonObject o;
    o.insert(QStringLiteral("key"), m.key);
    o.insert(QStringLiteral("subtest"), nullable(m.subTestId));
    o.insert(QStringLiteral("label"), m.label);
    o.insert(QStringLiteral("value"), m.isNumeric() ? number(std::get<double>(m.value)) : QJsonValue(std::get<QString>(m.value)));
    o.insert(QStringLiteral("unit"), m.unit);
    o.insert(QStringLiteral("direction"), toKey(m.direction));
    o.insert(QStringLiteral("headline"), m.headline);
    return o;
}

QJsonObject seriesJson(const Series &s)
{
    QJsonArray points;
    for (const QPointF &p : s.points)
        points.append(QJsonArray{number(p.x()), number(p.y())});
    QJsonObject o;
    o.insert(QStringLiteral("key"), s.key);
    o.insert(QStringLiteral("label"), s.label);
    o.insert(QStringLiteral("x"), QJsonObject{{QStringLiteral("label"), s.xLabel}, {QStringLiteral("unit"), s.xUnit}});
    o.insert(QStringLiteral("yUnit"), s.yUnit);
    o.insert(QStringLiteral("points"), points);
    return o;
}

QString textMetric(const TestResult &r, const char *key)
{
    const Metric *m = r.metric(QLatin1StringView(key));
    return m && !m->isNumeric() ? std::get<QString>(m->value) : QString();
}

QJsonObject testJson(const ResultJson &in, const TestResult &t)
{
    QJsonObject o;
    o.insert(QStringLiteral("id"), t.testId);
    o.insert(QStringLiteral("name"), in.testName ? in.testName(t.testId) : t.testId);
    o.insert(QStringLiteral("testVersion"), t.testVersion);
    o.insert(QStringLiteral("formulaVersion"), t.formulaVersion);
    o.insert(QStringLiteral("status"), toKey(t.status));
    o.insert(QStringLiteral("reason"), nullable(t.statusReason));
    // A test with no score has none: never a 0 (a plausible wrong score is worse than a missing one).
    o.insert(QStringLiteral("score"), optNumber(t.score));

    const QStringList selected = t.options.value(QString(kSubTestsOptionKey)).toStringList();
    // The sub-tests the run was limited to (empty = the test's whole run).
    const QStringList selection = selected;
    o.insert(QStringLiteral("note"), nullable(partialSelectionNote(t)));
    o.insert(QStringLiteral("scoreComplete"), t.score.has_value());
    o.insert(QStringLiteral("selection"), selection.isEmpty() ? QJsonValue() : QJsonValue(QJsonArray::fromStringList(selection)));
    o.insert(QStringLiteral("startedAt"), timeOrNull(t.startedAt));
    o.insert(QStringLiteral("durationMs"), double(t.durationMs));

    QJsonObject options;
    for (auto it = t.options.begin(); it != t.options.end(); ++it)
        options.insert(it.key(), variantToJson(it.value()));
    o.insert(QStringLiteral("options"), options);

    QJsonObject subs;
    for (const SubResult &s : t.subResults)
        subs.insert(s.id, QJsonObject{{QStringLiteral("status"), toKey(s.status)},
                                      {QStringLiteral("reason"), nullable(s.reason)},
                                      {QStringLiteral("score"), optNumber(s.score)}});
    o.insert(QStringLiteral("subtests"), subs);

    QJsonArray metrics;
    for (const Metric &m : t.metrics)
        metrics.append(metricJson(m));
    o.insert(QStringLiteral("metrics"), metrics);
    QJsonArray series;
    for (const Series &s : t.series)
        series.append(seriesJson(s));
    o.insert(QStringLiteral("series"), series);

    if (t.testId == QLatin1StringView("npu")) {
        const QString runtime = textMetric(t, "device.runtime");
        const QString engine = textMetric(t, "engine.name");
        if (runtime.isEmpty() && engine.isEmpty()) {
            o.insert(QStringLiteral("engine"), QJsonValue());
        } else {
            o.insert(QStringLiteral("engine"),
                     QJsonObject{{QStringLiteral("runtime"), nullable(runtime)},
                                 {QStringLiteral("engine"), nullable(engine)},
                                 {QStringLiteral("packVersion"), nullable(textMetric(t, "models.pack_version"))},
                                 {QStringLiteral("perfRequest"), nullable(textMetric(t, "npu.perf_request"))},
                                 {QStringLiteral("llmRateBasis"), nullable(textMetric(t, "llm.rate_basis"))}});
        }
    }
    if (in.includeRaw) {
        QJsonArray raw;
        for (const RawMetric &r : in.raw.value(t.testId)) {
            QJsonArray w;
            for (double d : r.windows)
                w.append(number(d));
            raw.append(QJsonObject{{QStringLiteral("metric"), r.key}, {QStringLiteral("unit"), r.unit}, {QStringLiteral("windows"), w}});
        }
        o.insert(QStringLiteral("raw"), raw);
    }
    return o;
}

QJsonObject busyJson(const QJsonObject &systemData)
{
    const QJsonObject rec = systemData.value(QLatin1String("busy_at_start")).toObject();
    QJsonArray sources;
    bool busy = false;
    if (!rec.isEmpty()) {
        const QJsonValue load = rec.value(QStringLiteral("load_percent"));
        if (load.isDouble() && load.toDouble() >= kBusyLevelPercent) {
            busy = true;
            sources.append(QStringLiteral("cpu"));
        }
        if (rec.value(QStringLiteral("disk_busy")).toBool()) {
            busy = true;
            sources.append(QStringLiteral("disk"));
        }
    }
    return {{QStringLiteral("checked"), !rec.isEmpty()}, {QStringLiteral("busy"), busy}, {QStringLiteral("sources"), sources}};
}

} // namespace

bool isSensitiveSystemKey(const QString &key)
{
    static const QRegularExpression re(QStringLiteral("^(serial.*|.*uuid.*|.*serial_?number.*|mac|mac[_-].*|macaddr.*|.*[_-]mac)$"),
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(key).hasMatch();
}

QJsonObject resultToJson(const ResultJson &in)
{
    QJsonObject root;
    root.insert(QStringLiteral("schema"), QLatin1String(kResultSchema));
    root.insert(QStringLiteral("schemaVersion"), QLatin1String(kResultSchemaVersion));

    QJsonObject run;
    run.insert(QStringLiteral("id"), in.run.uuid.toString(QUuid::WithoutBraces));
    run.insert(QStringLiteral("source"), in.source);
    run.insert(QStringLiteral("status"), toKey(in.run.status));
    run.insert(QStringLiteral("startedAt"), timeOrNull(in.run.startedAt));
    run.insert(QStringLiteral("finishedAt"), timeOrNull(in.run.finishedAt));
    run.insert(QStringLiteral("app"), QJsonObject{{QStringLiteral("version"), in.run.appVersion}, {QStringLiteral("build"), in.run.appBuild}});
    run.insert(QStringLiteral("requested"),
               QJsonObject{{QStringLiteral("tests"), QJsonArray::fromStringList(in.requestedTests)},
                           {QStringLiteral("subtests"), QJsonArray::fromStringList(in.requestedSubtests)},
                           {QStringLiteral("raw"), in.includeRaw}});
    run.insert(QStringLiteral("busy"), busyJson(in.run.system.data));
    run.insert(QStringLiteral("overall"), optNumber(in.run.overall));
    run.insert(QStringLiteral("overallPartial"), isPartialRun(in.run.status) || !in.run.overall.has_value());
    if (in.exitCode)
        run.insert(QStringLiteral("exitCode"), *in.exitCode);
    root.insert(QStringLiteral("run"), run);

    QJsonObject system = guarded(in.run.system.data).toObject();
    system.insert(QStringLiteral("sysinfoVersion"), in.run.system.version);
    system.insert(QStringLiteral("machineLabel"), in.run.system.machineLabel);
    system.remove(QStringLiteral("busy_at_start"));  // the run's own block says it
    root.insert(QStringLiteral("system"), system);

    QJsonArray tests;
    for (const TestResult &t : in.tests)
        tests.append(testJson(in, t));
    root.insert(QStringLiteral("tests"), tests);

    // One pass over every string in the file: no home folder, no URL credentials.
    return redactedValue(root).toObject();
}

QByteArray resultToJsonBytes(const ResultJson &in)
{
    return QJsonDocument(resultToJson(in)).toJson(QJsonDocument::Indented);
}

} // namespace sb
