// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The NPU score, formula v1 (Phase 4c design §10).
//
//   normalise    n = r / A (higher-is-better throughput)
//   groups       three equal thirds, one per sub-test (locked):
//                  classify (1/3): classify.imgs  1.0
//                  detect   (1/3): detect.imgs    1.0
//                  llm      (1/3): llm.tps        1.0  (TTFT is reported, not scored, N7)
//   NPU score    round(1000 x exp(sum W.ln G)), sub-scores round(1000 x G);
//                a total only for an Ok result (a Partial keeps the sub-scores
//                of its complete groups); a failed sub-test drops only its own
//                sub-score.
//
// The LLM anchor has a second value for results whose `llm.rate_basis` is "decode" (Phase 4d §13.8.2): Qualcomm's rate leaves
// prompt processing out, and the one above (Intel's window rate) includes it, so a decode-basis rate is scored against a
// decode-only anchor from the same anchor machine. A result with no `llm.rate_basis` (every Intel result) or "window" is
// scored exactly as before; any other value fails closed (no LLM sub-score, no total). Until the project owner approves the decode
// anchor's value it is 0, "not set": decode-basis results get no LLM sub-score and no total. formulaVersion stays 1:
// no stored result's score changes, because no Intel run carries the metric and no decode-basis run exists yet.
//
// The anchors are calibrated to the NPU anchor machine (Intel Core Ultra 7 268V / Intel
// AI Boost), pack_version "2" at formulaVersion 1, dated 2026-11-22 from the
// stable run cluster (runs 8–11; run 7's classify warm-up outlier is excluded)
// so that machine's own medians normalise to 1,000 (§16.3). The three values are
// recorded in formula_v1.cpp; keep the exact digits there. formulaVersion
// bumps whenever a real anchor changes, exactly as Storage's placeholder →
// frozen discipline (4b commit 6ffcc01 kept testVersion 1 / formulaVersion 0
// until task 13).

#include "core/result.h"
#include "core/scoring.h"

namespace sb::npu::formula_v1 {

inline constexpr double kScale = 1000.0;

// The three groups, their weights and their metrics' anchors and weights (§10), for results on the window basis.
const QVector<GeometricGroup> &groups();

// Which way a result's llm.tps was counted.
enum class RateBasis { Window, Decode, Unknown };
RateBasis rateBasisOf(const TestResult &result);

// The decode anchor (tok/s), 0 while it isn't set.
double llmDecodeAnchor();

// score() with an explicit decode anchor: the seam tst_npu_formula uses to exercise the decode path before the real anchor is
// set. score() itself always passes the constant in formula_v1.cpp.
ScoreBreakdown scoreWithDecodeAnchor(const TestResult &result, double decodeAnchor);

// Why a result has no LLM sub-score and no total, in a sentence for the Detail page; "" when nothing is wrong.
QString scoreNote(const TestResult &result);

// score() for the NPU test: the total (Ok results only) and the sub-scores.
ScoreBreakdown score(const TestResult &result);

} // namespace sb::npu::formula_v1
