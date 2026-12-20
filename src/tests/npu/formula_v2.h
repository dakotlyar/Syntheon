// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The NPU score, formula v2 (Phase 4d §15.4), for results with testVersion 2: the test that asks every NPU for its top speed
// first. Same shape as formula v1 (three equal thirds, geometric, round(1000 x ...)), but four anchors, because Intel's LLM rate
// includes prompt processing (window) and Qualcomm's doesn't (decode, §13.8):
//   classify.imgs / classifyAnchor, detect.imgs / detectAnchor,
//   llm.tps / llmWindowAnchor (a result with no llm.rate_basis, or "window") or / llmDecodeAnchor ("decode").
// An anchor that is 0 is "not set" and fails closed: its group has no sub-score, and with any group missing there is no total.
// All four are 0 until the project owner approves values from the combined anchor session (constitution article 4).
// formula_v1 stays exactly as it was and scores testVersion 1 results; NpuTest::score() picks by the result's testVersion.

#include "core/result.h"
#include "core/scoring.h"

namespace sb::npu::formula_v2 {

struct Anchors {
    double classify = 0.0;     // img/s
    double detect = 0.0;       // img/s
    double llmWindow = 0.0;    // tok/s, prompt processing included (Intel)
    double llmDecode = 0.0;    // tok/s, decode only (Qualcomm)
};

// The shipped anchors (all 0 = not set).
Anchors anchors();

// score() with explicit anchors: the seam tst_npu_formula uses to exercise the maths before the real values are approved.
ScoreBreakdown scoreWithAnchors(const TestResult &result, const Anchors &a);
ScoreBreakdown score(const TestResult &result);

// The AMD case (Phase 4e, article 4): classify and the LLM are Ok and detect is N/A with the "isn't available on AMD NPUs yet" reason, which is
// not a failure. The NPU total is then the same weighted geometric mean over those two groups, each weighing a half. Any other missing or
// failed workload keeps the three-group rule (no total). Pure over the sub-results, so the test run and the score agree on it.
bool isAmdTwoOfThree(const QVector<SubResult> &subResults);

// Why a result has no score or only some, in a sentence for the Detail page; "" when nothing is wrong.
QString scoreNote(const TestResult &result);
QString scoreNoteWithAnchors(const TestResult &result, const Anchors &a);

} // namespace sb::npu::formula_v2
