// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/models/live_model.h"
#include "app/models/plain_names.h"

#include "app/models/detail_blocks.h"
#include "core/units.h"

#include <algorithm>
#include <cmath>

namespace sb {

namespace {

// The series that can be charted, with their axes (as on the detail pages).
struct SeriesStyle {
    const char *key;
    const char *title;
    const char *xUnit;
    const char *yUnit;
    bool log;
};
constexpr SeriesStyle kSeries[] = {
    {"telemetry.clock", "Clock (CPUs running the test, MHz)", "s", "MHz", false},
    // Shown only when the clock can't be read.
    {"telemetry.temp", "Temperature (°C)", "s", "°C", false},
    {"latency_curve", "Latency by buffer size", "KiB", "ns", true},
};
const QString kClockKey = QStringLiteral("telemetry.clock");
const QString kTempKey = QStringLiteral("telemetry.temp");

const SeriesStyle *styleOf(const QString &key)
{
    for (const SeriesStyle &s : kSeries) {
        if (key == QLatin1StringView(s.key))
            return &s;
    }
    return nullptr;
}

QString valueWithUnit(double value, const QString &unit)
{
    if (unit == QLatin1StringView("MHz"))
        return QStringLiteral("%1 GHz").arg(value / 1000.0, 0, 'f', 1);
    return Units::format(value, unit);
}

ChartAxis xAxisFor(const SeriesStyle &style, const QVector<QPointF> &points, double xMax)
{
    ChartAxis a;
    const auto tick = [&a](double x, const QString &label) {
        a.tickValues << x;
        a.tickLabels << label;
    };
    if (style.log) {
        a.scale = ChartAxis::Scale::Log2;
        const std::pair<double, const char *> sizes[] = {{4, "4K"},       {16, "16K"},   {64, "64K"},     {256, "256K"},
                                                         {1024, "1M"},    {4096, "4M"},  {16384, "16M"},  {65536, "64M"},
                                                         {262144, "256M"}, {1048576, "1G"}};
        // With the end known, the x range is fixed from the first point.
        for (const auto &[x, label] : sizes) {
            if (xMax <= 0 || x <= xMax)
                tick(x, QLatin1StringView(label));
        }
        if (xMax > 0 && (a.tickValues.isEmpty() || a.tickValues.last() < xMax))
            tick(xMax, hoverValue(xMax, QStringLiteral("KiB")));
    } else {
        const double end = points.last().x();
        for (int t = 0; t == 0 || t < end - 15; t += 60)
            tick(t, QStringLiteral("%1 s").arg(t));
    }
    return a;
}

} // namespace

void LiveModel::clear(const QString &colorToken)
{
    m_colorToken = colorToken;
    m_kind.clear();
    m_series.clear();
    m_valueText.clear();
    m_valueLabel.clear();
    m_points.clear();
    m_thinning.clear();
    m_xMax = 0;
    m_chart.clear();
    m_readings.clear();
    emit changed();
}

void LiveModel::apply(const QVector<LiveValue> &values)
{
    bool moved = false, redraw = false;
    for (const LiveValue &v : values) {
        if (!std::isfinite(v.value))
            continue;
        if (!v.x) {
            addReading(v);
            m_kind = QStringLiteral("readings");
        } else if (styleOf(v.key)) {
            addPoint(v);
            m_kind = QStringLiteral("chart");
            redraw = true;
        } else {
            continue;
        }
        moved = true;
    }
    if (redraw)
        rebuildChart();
    if (moved)
        emit changed();
}

void LiveModel::addPoint(const LiveValue &v)
{
    if (styleOf(v.key)->log) {
        QVector<QPointF> &points = m_points[v.key];
        const auto at = std::lower_bound(points.begin(), points.end(), *v.x,
                                         [](const QPointF &p, double x) { return p.x() < x; });
        // A point measured again (a RAM target on the grid) replaces the old one.
        if (at != points.end() && at->x() == *v.x)
            at->setY(v.value);
        else
            points.insert(at, {*v.x, v.value});
    } else {
        addSample(v.key, {*v.x, v.value});
    }
    if (v.xMax)
        m_xMax = *v.xMax;
    // The clock wins over the temperature.
    if (!(v.key == kTempKey && m_points.contains(kClockKey)))
        m_series = v.key;
    if (v.key == m_series) {
        m_valueText = valueWithUnit(v.value, v.unit);
        m_valueLabel = v.label;
    }
}

void LiveModel::addSample(const QString &key, QPointF point)
{
    QVector<QPointF> &points = m_points[key];
    Thinning &t = m_thinning[key];
    if (!points.isEmpty() && point.x() <= points.last().x()) {
        points.last().setY(point.y());  // the same second again
        return;
    }
    if (t.loose)
        points.removeLast();
    points.append(point);
    t.loose = t.seen++ % t.stride != 0;
    if (points.size() <= kMaxPoints)
        return;
    // Full: every other point of the grid goes (the first stays), and the newest stays.
    const QPointF newest = points.last();
    const qsizetype grid = points.size() - (t.loose ? 1 : 0);
    qsizetype kept = 0;
    for (qsizetype i = 0; i < grid; i += 2)
        points[kept++] = points[i];
    points.resize(kept);
    t.stride *= 2;
    t.loose = (t.seen - 1) % t.stride != 0;
    if (t.loose)
        points.append(newest);
}

void LiveModel::addReading(const LiveValue &v)
{
    // Plain name first, the stored one beside it (display only; the stored label is unchanged).
    const PlainName name = plainMeasurementName(metricDisplayName(v.label, v.key));
    const QVariantMap row{{QStringLiteral("key"), v.key},
                          {QStringLiteral("label"), name.plain},
                          {QStringLiteral("technical"), name.technical},
                          {QStringLiteral("valueText"), valueWithUnit(v.value, v.unit)}};
    for (QVariant &r : m_readings) {
        if (r.toMap().value(QStringLiteral("key")).toString() == v.key) {
            r = row;
            return;
        }
    }
    m_readings.append(row);
}

void LiveModel::rebuildChart()
{
    const SeriesStyle *style = styleOf(m_series);
    const QVector<QPointF> points = m_points.value(m_series);
    if (!style || points.isEmpty()) {
        m_chart.clear();
        return;
    }
    TestResult data;
    data.series.append({m_series, QString(), QString(), QLatin1StringView(style->xUnit), QString::fromUtf8(style->yUnit), points});
    LineChartBlock chart;
    chart.seriesKeys = {m_series};
    chart.xAxis = xAxisFor(*style, points, m_xMax);
    chart.yUnit = QString::fromUtf8(style->yUnit);
    if (style->log)
        chart.yAxis.scale = ChartAxis::Scale::Log10;
    DetailLayout layout;
    layout.blocks.append({QString::fromUtf8(style->title), chart});
    m_chart = buildDetailBlocks(layout, data, m_colorToken).value(0).toMap();
}

} // namespace sb
