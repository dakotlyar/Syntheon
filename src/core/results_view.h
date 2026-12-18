// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/result.h"

#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

namespace sb {

// What the Results screen draws from a run (Phase UI design §5 and §8 item 9).
// Pure functions over stored data: no test version, formula or stored value
// changes, and old runs get the same treatment.

inline constexpr double kRingSweep = 270.0;     // degrees of the whole track
inline constexpr double kRingGap = 3.0;         // between two arcs
inline constexpr double kRingMinArc = 3.0;      // a share is never thinner than this
inline constexpr double kRingGuardTolerance = 0.5;  // the arcs' scores may differ from the stored overall by this much
inline constexpr double kChangeGrayBelowPercent = 3.0;  // runs vary by up to 3% on their own

struct RingArc {
    QString testId;
    double score = 0;
    double share = 0;   // score / the sum of the arcs' scores
    double start = 0;   // degrees from the start of the track
    double sweep = 0;
    bool sample = false;  // a placeholder's made-up score (old runs): drawn gray
};

struct RingModel {
    enum class Kind { Scored, Nothing, Battery };
    Kind kind = Kind::Nothing;
    QVector<RingArc> arcs;
    double filledSweep = 0;  // how much of the track holds arcs and gaps: 270 x scored / expected
    int scored = 0;          // tests with a score that count
    int expected = 0;        // tests in the run that count and weren't N/A
    // The arcs' scores don't add up to the stored overall (a formula that changed): one neutral arc, no shares.
    bool neutral = false;
};

// `countsTowardOverall` says which tests are in the overall. `expectedIds`: the tests the run planned (a run that
// is still going only has the finished ones in `tests`); empty = those in `tests` that count and weren't N/A.
// `isSample` marks a placeholder test's made-up score.
RingModel computeRing(const QVector<TestResult> &tests, std::optional<double> storedOverall,
                      const std::function<bool(const QString &)> &countsTowardOverall, const QStringList &expectedIds,
                      const std::function<bool(const TestResult &)> &isSample);

// "Overall score 5,043, from 5 of 5 tests. CPU 1,284, 25%. RAM 612, 12%. …": the ring's one text description.
QString ringDescription(const RingModel &ring, const QString &overallText, const std::function<QString(const QString &)> &nameOf,
                        const std::function<QString(const RingArc &)> &scoreOf);

// ---- the change since the previous run (§8 item 9) ----
struct ChangeSince {
    enum class Kind { None, First, Gray, Up, Down };
    Kind kind = Kind::None;  // None: this test has no score, so nothing is said
    double percent = 0;
    QString text;            // "First result", "+2% vs last", "−6% vs last"
};

// Only when this test ended Ok (otherwise Kind::None) and against an earlier one that ended Ok too: an earlier Partial or
// stopped result is skipped, not compared. The newest earlier run where the same test gave a score on the same machine, with the same test and formula
// versions and the same options. `nextEarlier` hands out earlier runs newest first (nullopt at the end); at most
// `maxLooked` are looked at. Gray (not green or red) when either run started on a busy PC, or under 3%.
// The overall score has no change (it depends on which tests ran).
ChangeSince changeSince(const TestResult &now, const RunRecord &run, const std::function<std::optional<RunRecord>()> &nextEarlier,
                        int maxLooked = 40);
// The lookup reads the newest 200 runs overall (the caller's list), then keeps those of this machine, and 40 of them are loaded: a deliberate
// limit, so a very long history can show "First result" for a test last run long ago.

// "+2%", "−1%", "0%" (a real minus sign).
QString signedPercent(double percent);

// "22 minutes", "1 minute", "45 seconds"; empty for no duration.
QString durationWords(qint64 seconds);

} // namespace sb
