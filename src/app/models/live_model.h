// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/live_value.h"

#include <QMap>
#include <QObject>
#include <QPointF>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace sb {

// What the running screen's live card shows for the test now running: a chart
// (the CPU clock, the RAM latency curve), a list of readings, or nothing.
// RunController fills it once a second.
class LiveModel : public QObject
{
    Q_OBJECT
    // "" (nothing yet: show the stage), "chart" or "readings": whichever the
    // last value was.
    Q_PROPERTY(QString kind READ kind NOTIFY changed)
    // For LineChart.qml, the same map a detail page's chart block has: points,
    // logX, logY, xTicks, yTicks, yUnit, xUnit, markers, annotations,
    // colorToken, title. Empty until there is a point.
    Q_PROPERTY(QVariantMap chart READ chart NOTIFY changed)
    // The chart's latest value ("4.7 GHz") and what it is.
    Q_PROPERTY(QString valueText READ valueText NOTIFY changed)
    Q_PROPERTY(QString valueLabel READ valueLabel NOTIFY changed)
    // [{key, label, valueText}], in the order they first arrived.
    Q_PROPERTY(QVariantList readings READ readings NOTIFY changed)

public:
    static constexpr int kMaxPoints = 300;

    explicit LiveModel(QObject *parent = nullptr) : QObject(parent) {}

    QString kind() const { return m_kind; }
    QVariantMap chart() const { return m_chart; }
    QString valueText() const { return m_valueText; }
    QString valueLabel() const { return m_valueLabel; }
    QVariantList readings() const { return m_readings; }
    // The points kept for a series key (tests).
    QVector<QPointF> points(const QString &key) const { return m_points.value(key); }

    // A new test: forget everything.
    void clear(const QString &colorToken = {});
    // Takes the values in order and emits changed() once.
    void apply(const QVector<LiveValue> &values);

signals:
    void changed();

private:
    void addPoint(const LiveValue &v);
    // A sample of a time series: the whole run stays, ever more thinly.
    void addSample(const QString &key, QPointF point);
    void addReading(const LiveValue &v);
    void rebuildChart();

    QString m_colorToken;
    QString m_kind, m_series, m_valueText, m_valueLabel;
    QMap<QString, QVector<QPointF>> m_points;  // by series key, sorted by x
    // For a time series: every `stride`th sample is kept, plus the newest
    // (`loose` while it is only there as the newest).
    struct Thinning {
        int stride = 1, seen = 0;
        bool loose = false;
    };
    QMap<QString, Thinning> m_thinning;
    double m_xMax = 0;
    QVariantMap m_chart;
    QVariantList m_readings;
};

} // namespace sb
