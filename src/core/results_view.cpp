// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/results_view.h"

#include "core/busy_monitor.h"
#include "core/units.h"

#include <QObject>

#include <algorithm>
#include <cmath>

namespace sb {

RingModel computeRing(const QVector<TestResult> &tests, std::optional<double> storedOverall,
                      const std::function<bool(const QString &)> &counts, const QStringList &expectedIds,
                      const std::function<bool(const TestResult &)> &isSample)
{
    RingModel ring;
    // A run with no counted test at all is a Battery run: no arc, its own words.
    bool anyCounted = false, anyBattery = false;
    for (const TestResult &t : tests) {
        anyCounted = anyCounted || counts(t.testId);
        anyBattery = anyBattery || t.testId == QLatin1String("battery");
    }
    if (!anyCounted && anyBattery) {
        ring.kind = RingModel::Kind::Battery;
        return ring;
    }

    QVector<RingArc> arcs;
    int expected = 0;
    double sum = 0, sumOfScored = 0;
    for (const TestResult &t : tests) {
        if (!counts(t.testId))
            continue;
        if (t.status != Status::NotAvailable)
            ++expected;
        if (t.score) {
            ++ring.scored;
            sumOfScored += *t.score;
            if (*t.score > 0) {  // a score of 0 gets no arc
                RingArc a;
                a.testId = t.testId;
                a.score = *t.score;
                a.sample = isSample && isSample(t);
                arcs.append(a);
                sum += *t.score;
            }
        }
    }
    if (!expectedIds.isEmpty()) {
        int planned = 0;
        for (const QString &id : expectedIds)
            planned += counts(id) ? 1 : 0;
        expected = std::max(expected, planned);
    }
    expected = std::max(expected, ring.scored);
    ring.expected = expected;
    if (ring.scored == 0 || arcs.isEmpty()) {
        ring.kind = RingModel::Kind::Nothing;
        return ring;
    }
    ring.kind = RingModel::Kind::Scored;
    ring.filledSweep = kRingSweep * double(ring.scored) / double(expected);

    // The guard: the arcs must add up to the stored overall, or the shares would be a made-up picture.
    if (storedOverall && std::abs(sumOfScored - *storedOverall) > kRingGuardTolerance) {
        ring.neutral = true;
        RingArc a;
        a.score = *storedOverall;
        a.share = 1;
        a.start = 0;
        a.sweep = ring.filledSweep;
        ring.arcs.append(a);
        return ring;
    }

    const int n = int(arcs.size());
    const double gaps = n > 1 ? kRingGap * (n - 1) : 0.0;
    const double room = std::max(0.0, ring.filledSweep - gaps);
    for (RingArc &a : arcs) {
        a.share = a.score / sum;
        a.sweep = room * a.share;
    }
    // Never under 3 degrees: the extra comes from the largest arc. The row still shows the true number.
    double extra = 0;
    for (RingArc &a : arcs) {
        if (a.sweep < kRingMinArc) {
            extra += kRingMinArc - a.sweep;
            a.sweep = kRingMinArc;
        }
    }
    if (extra > 0) {
        auto largest = std::max_element(arcs.begin(), arcs.end(), [](const RingArc &x, const RingArc &y) { return x.sweep < y.sweep; });
        largest->sweep = std::max(kRingMinArc, largest->sweep - extra);
    }
    double at = 0;
    for (RingArc &a : arcs) {
        a.start = at;
        at += a.sweep + kRingGap;
    }
    ring.arcs = arcs;
    return ring;
}

QString ringDescription(const RingModel &ring, const QString &overallText, const std::function<QString(const QString &)> &nameOf,
                        const std::function<QString(const RingArc &)> &scoreOf)
{
    if (ring.kind == RingModel::Kind::Nothing)
        return QObject::tr("No test gave a score");
    if (ring.kind == RingModel::Kind::Battery)
        return QObject::tr("Battery run. Battery life isn't part of the overall score");
    QString text = ring.expected == 1 ? QObject::tr("Overall score %1, from 1 of 1 test.").arg(overallText)
                                      : QObject::tr("Overall score %1, from %2 of %3 tests.").arg(overallText).arg(ring.scored).arg(ring.expected);
    if (ring.neutral)
        return text;
    for (const RingArc &a : ring.arcs)
        text += QObject::tr(" %1 %2, %3%.").arg(nameOf(a.testId), scoreOf(a)).arg(int(std::lround(a.share * 100)));
    return text;
}

QString signedPercent(double percent)
{
    const long r = std::lround(percent);
    if (r == 0)
        return QStringLiteral("0%");
    return (r > 0 ? QStringLiteral("+") : QString(QChar(0x2212))) + QString::number(std::labs(r)) + QLatin1Char('%');
}

QString durationWords(qint64 seconds)
{
    if (seconds <= 0)
        return {};
    if (seconds < 60)
        return QObject::tr("%1 seconds").arg(seconds);
    const qint64 minutes = (seconds + 30) / 60;
    return minutes == 1 ? QObject::tr("1 minute") : QObject::tr("%1 minutes").arg(minutes);
}

ChangeSince changeSince(const TestResult &now, const RunRecord &run, const std::function<std::optional<RunRecord>()> &nextEarlier,
                        int maxLooked)
{
    ChangeSince c;
    // Only a test that ended Ok is compared; a Partial or any other ending on this side says nothing at all.
    if (!now.score || now.status != Status::Ok)
        return c;
    const auto labelOf = [](const RunRecord &r) { return r.system.machineLabel; };
    for (int i = 0; i < maxLooked; ++i) {
        const std::optional<RunRecord> earlier = nextEarlier();
        if (!earlier)
            break;
        if (earlier->uuid == run.uuid || earlier->startedAt >= run.startedAt || labelOf(*earlier) != labelOf(run))
            continue;
        for (const TestResult &t : earlier->tests) {
            if (t.testId != now.testId || t.status != Status::Ok || !t.score || *t.score <= 0 || t.testVersion != now.testVersion
                || t.formulaVersion != now.formulaVersion || t.options != now.options)
                continue;
            c.percent = (*now.score - *t.score) / *t.score * 100.0;
            const bool busy = busyNoteFor(run, {}).startedBusy || busyNoteFor(*earlier, {}).startedBusy;
            c.text = QObject::tr("%1 vs last").arg(signedPercent(c.percent));
            if (busy || std::abs(c.percent) < kChangeGrayBelowPercent)
                c.kind = ChangeSince::Kind::Gray;
            else
                c.kind = c.percent > 0 ? ChangeSince::Kind::Up : ChangeSince::Kind::Down;
            return c;
        }
    }
    c.kind = ChangeSince::Kind::First;
    c.text = QObject::tr("First result");
    return c;
}

} // namespace sb
