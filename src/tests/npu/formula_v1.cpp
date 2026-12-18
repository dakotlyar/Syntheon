// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/formula_v1.h"

namespace sb::npu::formula_v1 {

namespace {

// The NPU anchor machine's (Intel Core Ultra 7 268V / Intel AI Boost) stable-cluster medians
// (runs 8–11, cal. 2026-11-22; run 7's classify warm-up outlier excluded),
// pack_version "2". Each metric / its anchor → 1.0 → the anchor machine scores 1,000
// (§16.3). Never change a real anchor without bumping formulaVersion.
constexpr double kClassifyAnchor = 824.150456;  // img/s
constexpr double kDetectAnchor = 445.047930;    // img/s
constexpr double kLlmAnchor = 50.229020;        // tok/s

// The decode-only LLM anchor, for results with llm.rate_basis "decode" (Phase 4d §13.8): the same anchor machine's LLM rate
// with prompt processing left out, measured through the shipping engine in a developer build's calibration mode.
// NOT SET: 0 means a decode-basis result gets no LLM sub-score and no total. The project owner approves the value (constitution article 4)
// from the calibration session of §13.8.3 (date, run count, median and CV go in this comment); a one-line commit sets it.
constexpr double kLlmDecodeAnchor = 0.0;        // tok/s

} // namespace

const QVector<GeometricGroup> &groups()
{
    // Equal thirds across the three workloads (locked); TTFT is reported, not
    // scored (N7), so it is absent here.
    static const QVector<GeometricGroup> g = {
        {QStringLiteral("classify"), 1.0 / 3.0, {{QStringLiteral("classify.imgs"), kClassifyAnchor, 1.0}}},
        {QStringLiteral("detect"), 1.0 / 3.0, {{QStringLiteral("detect.imgs"), kDetectAnchor, 1.0}}},
        {QStringLiteral("llm"), 1.0 / 3.0, {{QStringLiteral("llm.tps"), kLlmAnchor, 1.0}}},
    };
    return g;
}

RateBasis rateBasisOf(const TestResult &result)
{
    const Metric *m = result.metric(QLatin1StringView("llm.rate_basis"));
    if (!m)
        return RateBasis::Window;   // every Intel result: the metric is absent
    if (m->isNumeric())
        return RateBasis::Unknown;
    const QString v = std::get<QString>(m->value);
    if (v == QLatin1String("window"))
        return RateBasis::Window;
    if (v == QLatin1String("decode"))
        return RateBasis::Decode;
    return RateBasis::Unknown;
}

double llmDecodeAnchor()
{
    return kLlmDecodeAnchor;
}

namespace {

// `groups()` with the LLM metric anchored to the decode anchor.
QVector<GeometricGroup> decodeGroups(double decodeAnchor)
{
    return {
        {QStringLiteral("classify"), 1.0 / 3.0, {{QStringLiteral("classify.imgs"), kClassifyAnchor, 1.0}}},
        {QStringLiteral("detect"), 1.0 / 3.0, {{QStringLiteral("detect.imgs"), kDetectAnchor, 1.0}}},
        {QStringLiteral("llm"), 1.0 / 3.0, {{QStringLiteral("llm.tps"), decodeAnchor, 1.0}}},
    };
}

// The classify and detect groups alone: a result that can't have an LLM sub-score still keeps theirs.
const QVector<GeometricGroup> &visionGroups()
{
    static const QVector<GeometricGroup> g = {groups().at(0), groups().at(1)};
    return g;
}

} // namespace

QString scoreNote(const TestResult &result)
{
    switch (rateBasisOf(result)) {
    case RateBasis::Window:
        return {};
    case RateBasis::Decode:
        return kLlmDecodeAnchor > 0.0 ? QString() : QStringLiteral("The LLM reference for this NPU isn't set yet, so there is no LLM score and no NPU score.");
    case RateBasis::Unknown:
        break;
    }
    return QStringLiteral("This result counts its LLM rate a way this version of Syntheon doesn't know, so there is no LLM score and no NPU score.");
}

ScoreBreakdown score(const TestResult &result)
{
    return scoreWithDecodeAnchor(result, kLlmDecodeAnchor);
}

ScoreBreakdown scoreWithDecodeAnchor(const TestResult &result, double decodeAnchor)
{
    // The rate basis picks the groups. Window (every Intel result) is the original path, untouched; decode scores the LLM
    // against the decode anchor once it is set; anything else, or a decode anchor not yet set, leaves the LLM group out
    // and the total off (a silently wrong score is worse than none).
    const RateBasis basis = rateBasisOf(result);
    const bool llmScored = basis == RateBasis::Window || (basis == RateBasis::Decode && decodeAnchor > 0.0);
    const QVector<GeometricGroup> used = basis == RateBasis::Decode && llmScored ? decodeGroups(decodeAnchor)
                                         : llmScored                             ? groups()
                                                                                 : visionGroups();
    const GeometricScore s = weightedGeometricScore(result, kScale, used);
    ScoreBreakdown b;
    b.subScores = s.groups;
    // A sub-test that ended in Error (or N/A, Stop) drops only its own
    // sub-score (group id == sub-test id, the RAM/Storage rule).
    for (const SubResult &sub : result.subResults) {
        if (sub.status != Status::Ok)
            b.subScores.remove(sub.id);
    }
    // Only an Ok result gets a total; a Partial keeps its complete sub-scores.
    if (llmScored && result.status == Status::Ok && b.subScores.size() == s.groups.size())
        b.total = s.total;
    return b;
}

} // namespace sb::npu::formula_v1
