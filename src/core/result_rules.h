// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/result.h"

#include <QString>

#include <functional>

namespace sb {

class ITest;

// Rules every result goes through before it's stored, whether it came from
// run() (orchestrator) or recover() (startup recovery):
//  - F3: a NaN or infinite metric makes it Status::Error, reason
//    "produced an invalid value for <metric>", with no score;
//  - only Ok/Partial results are scored, by the test's pure score() (P8);
//    sub-scores come from the breakdown, never from what run() put there;
//  - a score() that throws leaves the result unscored and calls onError.
void applyResultRules(const ITest &test, TestResult &result,
                      const std::function<void(const QString &message)> &onError);

// The note a result carries when only some of its sub-tests were run (`-s`). Storage reads faster on its own than after the
// full test's ~60 GB of writes, so a partial Storage result says it isn't comparable with the same part in a full run.
// "" for anything else. Words only: no score or measurement depends on it.
QString partialSelectionNote(const TestResult &result);

} // namespace sb
