// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/models/plain_names.h"

#include <QCoreApplication>
#include <QList>
#include <utility>

namespace sb {

namespace {

struct Pair {
    const char *stored;
    const char *plain;
};

// The storage test's patterns and latency figures, as stored.
const Pair kExact[] = {
    {"Seq 1M Q8T1", QT_TRANSLATE_NOOP("PlainNames", "Sequential, 8 at once")},
    {"Seq 1M Q1T1", QT_TRANSLATE_NOOP("PlainNames", "Sequential, one at a time")},
    {"Random 4K Q32T1", QT_TRANSLATE_NOOP("PlainNames", "Random, 32 at once")},
    {"Random 4K Q1T1", QT_TRANSLATE_NOOP("PlainNames", "Random, one at a time")},
    {"Latency (4K Q1T1)", QT_TRANSLATE_NOOP("PlainNames", "Response time")},
    {"Mixed 70/30 random", QT_TRANSLATE_NOOP("PlainNames", "Mixed reads and writes")},
    {"Mixed throughput", QT_TRANSLATE_NOOP("PlainNames", "Mixed reads and writes, speed")},
    {"Mixed IOPS", QT_TRANSLATE_NOOP("PlainNames", "Mixed reads and writes, per second")},
    {"p50 latency", QT_TRANSLATE_NOOP("PlainNames", "Typical response time")},
    {"p99 latency", QT_TRANSLATE_NOOP("PlainNames", "Slow responses (1 in 100)")},
    {"p99.9 latency", QT_TRANSLATE_NOOP("PlainNames", "Slowest responses (1 in 1000)")},
};

// "<pattern> <field>": the pattern is changed, the field says what was measured.
const Pair kFields[] = {
    {"read IOPS", QT_TRANSLATE_NOOP("PlainNames", "reads per second")},
    {"write IOPS", QT_TRANSLATE_NOOP("PlainNames", "writes per second")},
    {"read", QT_TRANSLATE_NOOP("PlainNames", "read speed")},
    {"write", QT_TRANSLATE_NOOP("PlainNames", "write speed")},
};

} // namespace

PlainName plainMeasurementName(const QString &stored)
{
    const QString name = stored.trimmed();
    for (const Pair &p : kExact) {
        if (name == QLatin1String(p.stored))
            return {QCoreApplication::translate("PlainNames", p.plain), name};
    }
    for (const Pair &pattern : kExact) {
        const QString prefix = QLatin1String(pattern.stored) + QLatin1Char(' ');
        if (!name.startsWith(prefix))
            continue;
        const QString field = name.mid(prefix.size());
        for (const Pair &f : kFields) {
            if (field == QLatin1String(f.stored))
                return {QCoreApplication::translate("PlainNames", pattern.plain) + QStringLiteral(" · ")
                            + QCoreApplication::translate("PlainNames", f.plain),
                        name};
        }
    }
    return {name, {}};
}

QString metricDisplayName(const QString &label, const QString &key)
{
    const QString l = label.trimmed();
    if (!l.isEmpty() && l != key)
        return l;
    QString words = key;
    words.replace(QLatin1Char('.'), QLatin1Char(' ')).replace(QLatin1Char('_'), QLatin1Char(' '));
    words = words.simplified();
    return words.isEmpty() ? key : words.at(0).toUpper() + words.mid(1);
}

} // namespace sb
