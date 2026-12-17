// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMetaType>
#include <QString>

#include <optional>

namespace sb {

// A measured value shown while a test runs (RunContext::live()). Display only:
// it is never stored or scored.
struct LiveValue {
    QString key;                 // the stored metric or series key: "latency_curve", "seq1m_q8t1.read"
    QString label;               // "Memory latency", "Sequential read"
    double value = 0;
    QString unit;
    std::optional<double> x;     // set = a point of series `key`; empty = a reading
    std::optional<double> xMax;  // the end of the x axis, when the test knows it
};

} // namespace sb

Q_DECLARE_METATYPE(sb::LiveValue)
