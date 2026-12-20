// SPDX-License-Identifier: GPL-3.0-or-later
// The AMD NPU path's pure parts (Phase 4e): the provider's operator report and the placement check, the LLM's fixed prompt and
// its window rules with 15 prompt tokens. Nothing here needs an NPU or the worker; the real runs are the AMD laptop's.
#include "tests/npu/worker/amd_rules.h"
#include "tests/npu/worker/llm_window.h"

#include <QTest>

namespace w = sb::npu::worker;

namespace {

// The shape of the report the provider wrote on the AMD test laptop for AMD's INT8 ResNet-50 (spike S-A3): 396 NPU operators,
// 2 of the provider's own CPU operators, one NPU subgraph. The real file is 246 KB; its other keys are what nodeStat and
// shapeInfo carry.
const char *kReport =
    "{\n"
    "  \"deviceStat\": [\n"
    "    {\"name\": \"all\", \"nodeNum\": 398, \"supportedOpType\": [\"::Add\", \"::Conv\", \"::DequantizeLinear\"]},\n"
    "    {\"name\": \"NPU\", \"nodeNum\": 396, \"supportedOpType\": [\"::Add\", \"::Conv\"]},\n"
    "    {\"name\": \"VITIS_EP_CPU\", \"nodeNum\": 2, \"supportedOpType\": [\"::DequantizeLinear\", \"::QuantizeLinear\"]}\n"
    "  ],\n"
    "  \"nodeStat\": [{\"name\": \"conv1 \\\"quoted\\\"\", \"device\": \"NPU\", \"shape\": [1, 3, 224, 224], \"scale\": -1.5e-3, \"ok\": true, \"none\": null}],\n"
    "  \"shapeInfo\": {\"input\": {\"dims\": [1, 224, 224, 3]}},\n"
    "  \"subgraphStat\": [{\"device\": \"DPU\", \"count\": 1}]\n"
    "}";

w::LlmCall full()
{
    return {256, w::kAmdLlmPromptTokens, "length", 190.0, 4800.0};
}

} // namespace

class TestNpuAmd : public QObject
{
    Q_OBJECT
private slots:
    void reportIsRead()
    {
        w::VitisReport r;
        std::string why;
        QVERIFY2(w::parseVitisReport(kReport, &r, &why), why.c_str());
        QCOMPARE(r.npuOps, 396);
        QCOMPARE(r.vitisCpuOps, 2);
        QCOMPARE(r.cpuOps, 0);
        QCOMPARE(r.npuSubgraphs, 1);
        QCOMPARE(r.otherSubgraphs, 0);
        QVERIFY(w::checkPlacement(r, 2, 1).empty());
    }

    void brokenReportsAreRefused()
    {
        w::VitisReport r;
        std::string why;
        QVERIFY(!w::parseVitisReport("", &r, &why));
        QVERIFY(!w::parseVitisReport("[]", &r, &why));
        QVERIFY(!w::parseVitisReport("{\"deviceStat\": []}", &r, &why));   // no subgraphStat
        QVERIFY(!w::parseVitisReport("{\"deviceStat\": [{\"name\": \"NPU\", \"nodeNum\": ", &r, &why));
        QVERIFY(!w::parseVitisReport("{\"deviceStat\": 3, \"subgraphStat\": []}", &r, &why));
    }

    // The ways a model ends up somewhere other than the NPU: each is an Error, never a score (EC-P7).
    void placementRulesFailClosed()
    {
        w::VitisReport ok;
        ok.npuOps = 396;
        ok.vitisCpuOps = 2;
        ok.npuSubgraphs = 1;
        QVERIFY(w::checkPlacement(ok, 2, 1).empty());

        w::VitisReport r = ok;
        r.cpuOps = 1;   // ONNX Runtime's own CPU provider got an operator
        QVERIFY(w::checkPlacement(r, 2, 1).find("CPU instead of the NPU") != std::string::npos);

        r = ok;
        r.vitisCpuOps = 3;   // more provider CPU operators than the pack allows
        QVERIFY(w::checkPlacement(r, 2, 1).find("CPU instead of the NPU") != std::string::npos);

        r = ok;
        r.otherSubgraphs = 1;
        QVERIFY(!w::checkPlacement(r, 2, 1).empty());

        r = ok;
        r.npuSubgraphs = 2;   // split into two NPU pieces
        QVERIFY(!w::checkPlacement(r, 2, 1).empty());

        r = ok;
        r.npuOps = 0;
        r.npuSubgraphs = 0;
        QVERIFY(!w::checkPlacement(r, 2, 1).empty());
    }

    void promptIdsAreTheFifteen()
    {
        const std::vector<std::int32_t> &ids = w::amdLlmPromptIds();
        QCOMPARE(int(ids.size()), w::kAmdLlmPromptTokens);
        QCOMPARE(ids.front(), 128000);   // <|begin_of_text|>
        QCOMPARE(ids.back(), 271);       // "\n\n" after the assistant header
    }

    void llmWindowCountsFifteenPromptTokens()
    {
        const w::LlmVerdict v = w::evaluateLlmWindow({full(), {120, w::kAmdLlmPromptTokens, "user", 190.0, 2600.0}}, false, w::kAmdLlmPromptTokens);
        QVERIFY2(v.ok, v.error.c_str());
        QCOMPARE(v.decodeTokens, (256 - 1) + (120 - 1));
        QVERIFY(v.cutLast);
        // Qualcomm's 20 are refused when the AMD count is asked for, and the other way round.
        QVERIFY(!w::evaluateLlmWindow({{256, 20, "length", 190.0, 4800.0}}, false, w::kAmdLlmPromptTokens).ok);
        QVERIFY(!w::evaluateLlmWindow({full()}, false).ok);
        // An early end (EOS) is an Error, as is a short call that wasn't cut.
        QVERIFY(!w::evaluateLlmWindow({{80, w::kAmdLlmPromptTokens, "eos", 190.0, 1500.0}}, false, w::kAmdLlmPromptTokens).ok);
    }
};

QTEST_GUILESS_MAIN(TestNpuAmd)
#include "tst_npu_amd.moc"
