// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/cli/cli_args.h"
#include "core/result.h"

#include <QVector>

namespace sb::cli {

// What the exit code is made of (design §2): the tests that ran, plus the ones
// that were dropped before the run as "not available". Pure, so it is tested.
// Precedence 4 > 1 > 3 > 0; a test with no score is never a 0.
struct Outcome {
    QVector<TestResult> tests;
    RunStatus runStatus = RunStatus::Completed;
    bool ran = false;           // an orchestrated run took place
    bool interrupted = false;   // a signal or a close event asked to stop
    // Tests with a sub-test that was named with -s and can't run on this PC: not available, so exit 3.
    QStringList namedUnavailable;
};
int exitCodeFor(const Outcome &outcome);

// Runs one command-line invocation (no window, no QML). Needs a QGuiApplication
// to exist. `noDisplay`: the Qt platform is "offscreen" because there is no
// display, so the GPU test is not available. Returns the exit code.
int run(const Args &args, bool noDisplay);

} // namespace sb::cli
