// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/formula_v2.h"

#include "tests/npu/formula_v1.h"

namespace sb::npu::formula_v2 {

namespace {

// Approved by the project owner (constitution article 4), measured 2026-12-19 on the anchor laptop in the testVersion 2 session.
// Same units as formula_v1: img/s for the two image workloads, tok/s for the LLM. Never change one without bumping formulaVersion.
constexpr double kClassifyAnchor = 1350.65;   // img/s
constexpr double kDetectAnchor = 493.71;      // img/s
constexpr double kLlmWindowAnchor = 50.172;   // tok/s, prompt processing included
constexpr double kLlmDecodeAnchor = 55.947;   // tok/s, decode only

constexpr double kScale = 1000.0;

double llmAnchorFor(formula_v1::RateBasis basis, const Anchors &a)
{
    return basis == formula_v1::RateBasis::Decode ? a.llmDecode : basis == formula_v1::RateBasis::Window ? a.llmWindow : 0.0;
}

} // namespace

Anchors anchors()
{
    return {kClassifyAnchor, kDetectAnchor, kLlmWindowAnchor, kLlmDecodeAnchor};
}

QString scoreNoteWithAnchors(const TestResult &result, const Anchors &a)
{
    const auto basis = formula_v1::rateBasisOf(result);
    if (basis == formula_v1::RateBasis::Unknown)
        return QStringLiteral("This result counts its LLM rate a way this version of Syntheon doesn't know, so there is no LLM score and no NPU score.");
    if (!(a.classify > 0.0) || !(a.detect > 0.0) || !(llmAnchorFor(basis, a) > 0.0))
        return QStringLiteral("The reference for this test version isn't set yet, so there are no scores.");
    return {};
}

QString scoreNote(const TestResult &result)
{
    return scoreNoteWithAnchors(result, anchors());
}

ScoreBreakdown scoreWithAnchors(const TestResult &result, const Anchors &a)
{
    const auto basis = formula_v1::rateBasisOf(result);
    const double llm = llmAnchorFor(basis, a);
    // Only the groups whose anchor is set (and whose LLM basis is known) are scored: a silently wrong score is worse than none.
    QVector<GeometricGroup> used;
    const double third = 1.0 / 3.0;
    if (a.classify > 0.0)
        used.append({QStringLiteral("classify"), third, {{QStringLiteral("classify.imgs"), a.classify, 1.0}}});
    if (a.detect > 0.0)
        used.append({QStringLiteral("detect"), third, {{QStringLiteral("detect.imgs"), a.detect, 1.0}}});
    if (llm > 0.0)
        used.append({QStringLiteral("llm"), third, {{QStringLiteral("llm.tps"), llm, 1.0}}});

    ScoreBreakdown b;
    if (used.isEmpty())
        return b;
    const GeometricScore s = weightedGeometricScore(result, kScale, used);
    b.subScores = s.groups;
    // A sub-test that ended in Error (or N/A, Stop) drops only its own sub-score.
    for (const SubResult &sub : result.subResults) {
        if (sub.status != Status::Ok)
            b.subScores.remove(sub.id);
    }
    // Only an Ok result with every group scored gets a total; a Partial keeps its complete sub-scores.
    if (used.size() == 3 && result.status == Status::Ok && b.subScores.size() == s.groups.size())
        b.total = s.total;
    return b;
}

ScoreBreakdown score(const TestResult &result)
{
    return scoreWithAnchors(result, anchors());
}

} // namespace sb::npu::formula_v2
