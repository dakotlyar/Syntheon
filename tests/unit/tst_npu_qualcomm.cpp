// SPDX-License-Identifier: GPL-3.0-or-later
// The Qualcomm NPU engine's pure parts (Phase 4d §5, §13.2): the worker's line protocol with noise mixed in, the decode rate
// and the LLM window's rules, the known-answer rules with fixed outputs, the compile cache's key, folder and pruning. Nothing
// here needs an NPU or the worker: the worker's real runs are the laptops'.
#include "dir_link.h"
#include "tests/npu/engine/qualcomm_cache.h"
#include "tests/npu/engine/qualcomm_engine.h"
#include "tests/npu/worker/cache_rules.h"
#include "tests/npu/worker/known_answer.h"
#include "tests/npu/worker/llm_window.h"
#include "tests/npu/worker/protocol.h"
#include "tests/npu/workloads/decode_rate.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <tuple>

using namespace sb::npu;
namespace w = sb::npu::worker;
namespace wl = sb::npu::workloads;

namespace {

bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(data);
    return true;
}

QualcommCacheKeyInputs baseInputs()
{
    QualcommCacheKeyInputs in;
    in.arch = 73;
    in.socName = QStringLiteral("Snapdragon(R) X Elite - X1E78100 - Qualcomm(R) Hexagon(TM) NPU");
    in.driverVersion = QStringLiteral("30.0.219.1000");
    in.ortVersion = QStringLiteral("1.30.0");
    in.providerVersion = QStringLiteral("2.9.0");
    in.qairtVersion = kQualcommQairtVersion;
    in.runtimeDigest = QStringLiteral("aa");
    in.modelDigest = QStringLiteral("bb");
    return in;
}

// A fake of the Windows folder-permission calls: a folder reads as made right unless the test says otherwise.
class FakeSecurity : public SecurityHost
{
public:
    QMap<QString, SecurityInfo> info;
    static SecurityInfo good(bool isProtected)
    {
        SecurityInfo i;
        i.ownerSid = QStringLiteral("S-1-5-32-544");
        i.daclPresent = true;
        i.daclProtected = isProtected;
        i.aces = {{QStringLiteral("S-1-5-32-544"), 0x1f01ff, true}, {QStringLiteral("S-1-5-18"), 0x1f01ff, true}, {QStringLiteral("S-1-5-32-545"), 0x1200a9, true}};
        return i;
    }
    bool createSecure(const QString &path, QString *) override
    {
        QDir().mkpath(path);
        if (!info.contains(QDir::cleanPath(path)))
            info.insert(QDir::cleanPath(path), good(true));
        return true;
    }
    bool read(const QString &path, SecurityInfo *out, QString *error) override
    {
        const QString p = QDir::cleanPath(path);
        if (!QFileInfo::exists(p)) {
            *error = QStringLiteral("not there");
            return false;
        }
        *out = info.contains(p) ? info.value(p) : good(false);
        return true;
    }
};

PinnedFile pin(const QString &name, const QByteArray &content)
{
    return {name, content.size(), QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex())};
}

struct SrcModel {
    QTemporaryDir dir;
    LoadedModel model;
};
void makeSource(SrcModel &s, const QString &name, const QByteArray &onnx, const QByteArray &data)
{
    s.model.name = name;
    s.model.dir = s.dir.path();
    s.model.path = s.dir.filePath(QStringLiteral("m.onnx"));
    QVERIFY(writeFile(s.model.path, onnx));
    QVERIFY(writeFile(s.dir.filePath(QStringLiteral("m.data")), data));
    QVERIFY(writeFile(s.dir.filePath(QStringLiteral("check.json")), "{}"));
    s.model.files = {pin(QStringLiteral("m.onnx"), onnx), pin(QStringLiteral("m.data"), data), pin(QStringLiteral("check.json"), "{}")};
}

} // namespace

class TestNpuQualcomm : public QObject
{
    Q_OBJECT

private slots:
    // ---- the line protocol

    void noiseIsNotProtocol()
    {
        for (const char *line : {"", "Error sending IOCTL to KMDF driver. Err: 0x5", "  SYNNPU1 {\"ev\":\"ready\"}",
                                 "note: SYNNPU1 {\"ev\":\"ready\"} mid-line", "synnpu1 {\"ev\":\"ready\"}", "SYNNPU1{\"ev\":\"ready\"}"}) {
            const w::ParsedLine p = w::parseLine(line);
            QVERIFY2(p.kind == w::LineKind::Noise, line);
        }
    }

    void messageRoundTrips()
    {
        w::Object o;
        o["ev"] = w::Value::ofString("result");
        o["units"] = w::Value::ofNumber(2500);
        o["seconds"] = w::Value::ofNumber(4.97);
        o["ok"] = w::Value::ofBool(true);
        o["note"] = w::Value::ofString("a \"quoted\" path C:\\x\\y\n\ttab \xC3\xA9 \xE2\x82\xAC");
        o["ids"] = w::Value::ofNumbers({529, 29989, 1792});
        o["nothing"] = w::Value();
        const std::string line = w::encodeLine(o);
        QVERIFY(line.rfind("SYNNPU1 ", 0) == 0);
        QVERIFY(line.find('\n') == std::string::npos);
        const w::ParsedLine p = w::parseLine(line + "\r");
        QVERIFY2(p.kind == w::LineKind::Message, p.problem.c_str());
        QCOMPARE(w::getString(p.message, "ev"), std::string("result"));
        QCOMPARE(w::getNumber(p.message, "units"), 2500.0);
        QCOMPARE(w::getNumber(p.message, "seconds"), 4.97);
        QVERIFY(w::getBool(p.message, "ok"));
        QCOMPARE(w::getString(p.message, "note"), std::string("a \"quoted\" path C:\\x\\y\n\ttab \xC3\xA9 \xE2\x82\xAC"));
        QVERIFY(w::getNumbers(p.message, "ids") && w::getNumbers(p.message, "ids")->size() == 3);
        QVERIFY(w::has(p.message, "nothing"));
    }

    void truncatedAndBrokenLinesAreMalformed()
    {
        const w::ParsedLine whole = w::parseLine("SYNNPU1 {\"ev\":\"result\",\"units\":12,\"seconds\":4.9}");
        QVERIFY(whole.kind == w::LineKind::Message);
        // Every strict prefix of a valid line that still starts with the marker is a protocol error, never a message.
        const std::string text = "SYNNPU1 {\"ev\":\"result\",\"units\":12,\"seconds\":4.9}";
        for (std::size_t n = 8; n < text.size(); ++n) {
            const w::ParsedLine p = w::parseLine(text.substr(0, n));
            QVERIFY2(p.kind == w::LineKind::Malformed, text.substr(0, n).c_str());
            QVERIFY(!p.problem.empty());
        }
        for (const char *line : {"SYNNPU1 ", "SYNNPU1 not json", "SYNNPU1 []", "SYNNPU1 {\"a\":}", "SYNNPU1 {\"a\":1,}",
                                 "SYNNPU1 {\"a\":{\"b\":1}}", "SYNNPU1 {\"a\":1} trailing", "SYNNPU1 {\"a\":\"x}",
                                 "SYNNPU1 {\"a\":\"\\ud800\"}", "SYNNPU1 {\"a\":1e999}", "SYNNPU1 {\"a\":[1,\"b\"]}", "SYNNPU1 {a:1}"})
            QVERIFY2(w::parseLine(line).kind == w::LineKind::Malformed, line);
    }

    void oversizedLineIsMalformed()
    {
        const std::string line = "SYNNPU1 {\"a\":\"" + std::string(w::kMaxLine, 'x') + "\"}";
        QVERIFY(w::parseLine(line).kind == w::LineKind::Malformed);
    }

    void aProtocolLineIsFramedAndStaysOneLineAfterUnfinishedNoise()
    {
        w::Object o;
        o["ev"] = w::Value::ofString("ready");
        const std::string text = w::frameLine(w::encodeLine(o));
        QVERIFY(text.size() > 2 && text.front() == '\n' && text.back() == '\n');
        // What arrives when the driver's text was cut off: "...(unfinished" + the framed line. Split on newlines, the answer is a
        // line of its own, and the leftover is noise.
        const std::string stream = "Error sending IOCTL (unfinished" + text + "more noise\n";
        std::vector<w::LineKind> kinds;
        std::size_t start = 0;
        for (std::size_t nl; (nl = stream.find('\n', start)) != std::string::npos; start = nl + 1)
            kinds.push_back(w::parseLine(stream.substr(start, nl - start)).kind);
        QCOMPARE(int(kinds.size()), 3);   // the unfinished text, the message, the next noise line
        QVERIFY(kinds[0] == w::LineKind::Noise);
        QVERIFY(kinds[1] == w::LineKind::Message);
        QVERIFY(kinds[2] == w::LineKind::Noise);
        // Without the leading newline the same bytes would have hidden the message in the noise.
        const std::string glued = "Error sending IOCTL (unfinished" + w::encodeLine(o) + "\n";
        QVERIFY(w::parseLine(glued.substr(0, glued.size() - 1)).kind == w::LineKind::Noise);
    }

    void checkFileParses()
    {
        w::Object o;
        std::string why;
        QVERIFY(w::parseJson("{\"boxes\": [1, 2, 3, 4, 5.5],\n \"class\": 281}", &o, &why));
        QCOMPARE(w::getNumber(o, "class"), 281.0);
        QVERIFY(!w::parseJson("{\"boxes\": [1, 2", &o, &why));
    }

    // ---- the decode rate (§13.2, §13.8.2)

    void decodeRateMinusOneRule()
    {
        // Two full calls: 256 tokens, 41.6 ms to the first token, 2,435.5 ms in all (S5c: 41.6 + 2,393.9).
        const wl::DecodeSum s = wl::decodeRate({{256, 41.6, 2435.5}, {256, 41.6, 2435.5}});
        QCOMPARE(s.calls, 2);
        QCOMPARE(s.tokens, std::int64_t(2 * 255));
        QVERIFY(std::abs(s.seconds - 2 * 2.3939) < 1e-9);
        QVERIFY(std::abs(s.rate() - 255.0 / 2.3939) < 1e-6);
    }

    void decodeRateCutCallCountsItsTokensSoFar()
    {
        const wl::DecodeSum s = wl::decodeRate({{256, 40.0, 2400.0}, {100, 40.0, 40.0 + 99.0 * 9.0}});
        QCOMPARE(s.tokens, std::int64_t(255 + 99));
        QCOMPARE(s.calls, 2);
    }

    void decodeRateSkipsCallsWithOneTokenOrNone()
    {
        const wl::DecodeSum s = wl::decodeRate({{1, 35.0, 36.0}, {0, 0.0, 0.0}, {-3, 1.0, 9.0}, {256, 40.0, 2440.0}});
        QCOMPARE(s.calls, 1);
        QCOMPARE(s.tokens, std::int64_t(255));
        QCOMPARE(wl::decodeRate({{1, 35.0, 36.0}}).rate(), 0.0);
        QCOMPARE(wl::decodeRate({}).rate(), 0.0);
    }

    void decodeRateNeverFoldsTokensWithoutTime()
    {
        // No decode time (the first token took the whole call), a negative one, and a non-number: none counts.
        const wl::DecodeSum s = wl::decodeRate({{256, 100.0, 100.0}, {256, 120.0, 100.0}, {256, 10.0, std::nan("")}, {256, 40.0, 2440.0}});
        QCOMPARE(s.calls, 1);
        QCOMPARE(s.tokens, std::int64_t(255));
    }

    // ---- the LLM window (§13.2)

    static w::LlmCall full(double ttft = 41.6, double decode = 2393.9)
    {
        return {256, 20, "length", ttft, decode};
    }

    void windowOfFullCallsAndACutOne()
    {
        const w::LlmVerdict v = w::evaluateLlmWindow({full(), full(), {120, 20, "user", 41.6, 1100.0}}, false);
        QVERIFY2(v.ok, v.error.c_str());
        QCOMPARE(v.calls, 3);
        QVERIFY(v.cutLast);
        QCOMPARE(v.decodeTokens, std::int64_t(255 + 255 + 119));
        QCOMPARE(v.ttftMs, 41.6);
    }

    void windowThatIsOnlyOneCutCallStillCounts()
    {
        // A chip slower than 51 tok/s never finishes one call in 5 s: that is still a window.
        const w::LlmVerdict v = w::evaluateLlmWindow({{200, 20, "user", 90.0, 4900.0}}, false);
        QVERIFY2(v.ok, v.error.c_str());
        QCOMPARE(v.decodeTokens, std::int64_t(199));
    }

    void anUncutCallThatStoppedEarlyIsAnError()
    {
        for (const w::LlmCall &c : {w::LlmCall{7, 20, "eos", 35.0, 80.0}, w::LlmCall{255, 20, "length", 35.0, 2400.0},
                                    w::LlmCall{256, 20, "eos", 35.0, 2400.0}, w::LlmCall{256, 20, "", 35.0, 2400.0},
                                    w::LlmCall{128, 20, "context_length", 35.0, 1200.0}}) {
            const w::LlmVerdict v = w::evaluateLlmWindow({full(), c}, false);
            QVERIFY2(!v.ok, c.stopReason.c_str());
            QVERIFY(v.error.find("stopped early") != std::string::npos);
        }
    }

    void promptThatIsNotTwentyTokensIsAnError()
    {
        const w::LlmVerdict v = w::evaluateLlmWindow({{256, 22, "length", 41.6, 2393.9}}, false);
        QVERIFY(!v.ok);
        QVERIFY(v.error.find("22") != std::string::npos);
    }

    void aCutCallBeforeTheEndIsAnError()
    {
        QVERIFY(!w::evaluateLlmWindow({{100, 20, "user", 40.0, 900.0}, full()}, false).ok);
    }

    void windowBelowTheFloorIsAnError()
    {
        // Eight decode tokens is the floor: a cut call of 8 tokens gives 7.
        QVERIFY(!w::evaluateLlmWindow({{8, 20, "user", 40.0, 70.0}}, false).ok);
        QVERIFY(w::evaluateLlmWindow({{9, 20, "user", 40.0, 70.0}}, false).ok);
        // A window Stop ended is cancelled by the workload layer, never scored: the floor doesn't apply.
        QVERIFY(w::evaluateLlmWindow({{2, 20, "user", 40.0, 50.0}}, true).ok);
        QVERIFY(!w::evaluateLlmWindow({}, false).ok);
    }

    void cpuLimit()
    {
        QVERIFY(w::checkCpuCores(5.0, 5.0).empty());      // 1.0 core: the NPU
        QVERIFY(w::checkCpuCores(7.5, 5.0).empty());      // exactly 1.5
        QVERIFY(!w::checkCpuCores(7.6, 5.0).empty());     // over
        QVERIFY(!w::checkCpuCores(55.0, 5.0).empty());    // 11 cores: device=CPU
        QCOMPARE(QString::fromStdString(w::checkCpuCores(55.0, 5.0)), QStringLiteral("The LLM didn't run on the NPU"));
        QVERIFY(!w::checkCpuCores(1.0, 0.0).empty());
        QVERIFY(!w::checkCpuCores(std::nan(""), 5.0).empty());
    }

    // ---- the known answers (§5.3), with fixed outputs

    void classifyKnownAnswer()
    {
        const float scores[] = {0.1f, 0.2f, 9.0f, 0.3f};
        QVERIFY(w::checkClassify(scores, 4, 2).empty());
        QVERIFY(!w::checkClassify(scores, 4, 1).empty());
        const float bad[] = {0.1f, std::nanf(""), 9.0f};
        QCOMPARE(w::topClass(bad, 3), -1);
        QVERIFY(!w::checkClassify(bad, 3, 2).empty());
        QVERIFY(!w::checkClassify(nullptr, 0, 0).empty());
        // A quantized classifier's integer logits: the class must be strictly ahead, a tie is no answer.
        const float quantized[] = {53, 142, 126, 126, 17};
        QVERIFY(w::checkClassify(quantized, 5, 1).empty());
        const float tied[] = {53, 142, 142, 126, 17};
        QVERIFY(!w::checkClassify(tied, 5, 1).empty());
    }

    // A YOLOv8-shaped output, channel-first: 4 box rows then `classes` score rows, `anchors` columns.
    static std::vector<float> yolo(std::size_t classes, std::size_t anchors,
                                   const std::vector<std::tuple<std::size_t, float, float, float, float, std::size_t, float>> &objects)
    {
        std::vector<float> out((4 + classes) * anchors, 0.0f);
        for (const auto &[a, cx, cy, wd, ht, cls, score] : objects) {
            out[0 * anchors + a] = cx;
            out[1 * anchors + a] = cy;
            out[2 * anchors + a] = wd;
            out[3 * anchors + a] = ht;
            out[(4 + cls) * anchors + a] = score;
        }
        return out;
    }

    void detectKnownAnswer()
    {
        const auto out = yolo(80, 100, {{3, 100, 100, 50, 80, 5, 0.9f}, {40, 300, 200, 60, 60, 0, 0.5f}, {41, 302, 201, 60, 60, 0, 0.4f},
                                        {77, 10, 10, 8, 8, 2, 0.1f}});
        std::vector<w::Detection> dets;
        std::string why;
        QVERIFY2(w::decodeYolo(out.data(), 84, 100, true, &dets, &why), why.c_str());
        QCOMPARE(dets.size(), std::size_t(2));   // the 0.1 is under the threshold, the 0.4 overlaps the 0.5 and is suppressed
        const std::vector<w::ExpectedBox> expected = {{75, 60, 125, 140, 5}, {270, 170, 330, 230, 0}};
        QVERIFY2(w::checkDetections(dets, expected).empty(), w::checkDetections(dets, expected).c_str());
        // A box that is there but with the wrong class, with too little overlap, or below the score: missed.
        QVERIFY(!w::checkDetections(dets, {{75, 60, 125, 140, 6}}).empty());
        QVERIFY(!w::checkDetections(dets, {{0, 0, 40, 40, 5}}).empty());
        QVERIFY(!w::checkDetections(dets, {{75, 60, 125, 140, 5}, {500, 500, 600, 600, 0}}).empty());
        QVERIFY(!w::checkDetections(dets, {}).empty());
        // The same output, anchor-first.
        std::vector<float> t(out.size());
        for (std::size_t c = 0; c < 84; ++c)
            for (std::size_t a = 0; a < 100; ++a)
                t[a * 84 + c] = out[c * 100 + a];
        std::vector<w::Detection> dets2;
        QVERIFY(w::decodeYolo(t.data(), 84, 100, false, &dets2, &why));
        QCOMPARE(dets2.size(), dets.size());
    }

    void detectRefusesNotANumberAndBadShapes()
    {
        auto out = yolo(80, 10, {{1, 100, 100, 50, 50, 1, 0.9f}});
        out[3] = std::nanf("");
        std::vector<w::Detection> d;
        std::string why;
        QVERIFY(!w::decodeYolo(out.data(), 84, 10, true, &d, &why));
        QVERIFY(!why.empty());
        QVERIFY(!w::decodeYolo(out.data(), 4, 10, true, &d, &why));
        QVERIFY(!w::decodeYolo(out.data(), 84, 0, true, &d, &why));
        std::vector<w::ExpectedBox> boxes;
        QVERIFY(!w::expectedBoxesFromNumbers({1, 2, 3, 4}, &boxes, &why));
        QVERIFY(!w::expectedBoxesFromNumbers({}, &boxes, &why));
        QVERIFY(w::expectedBoxesFromNumbers({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, &boxes, &why));
        QCOMPARE(boxes.size(), std::size_t(2));
    }

    void llmKnownAnswer()
    {
        const std::vector<std::int32_t> expected = {450, 7483, 310, 3444, 338, 3681, 29889};
        QVERIFY(w::checkTokens(expected, expected).empty());
        QVERIFY(w::checkTokens({450, 7483, 310, 3444, 338, 3681, 29889, 2}, expected).empty());   // more is fine: the first 7
        QVERIFY(!w::checkTokens({450, 7483, 310, 3444, 338, 3681}, expected).empty());             // too few
        QVERIFY(!w::checkTokens({450, 7483, 310, 3444, 338, 3681, 29892}, expected).empty());     // the last one differs
        QVERIFY(!w::checkTokens(expected, {}).empty());
    }

    // ---- the cache's arch and the SoC table

    void compatStringArch()
    {
        QCOMPARE(w::hexagonArchFromCompat("v2:6:2.53.0:5.53.0:73:0:0:0"), 73);
        QCOMPARE(w::hexagonArchFromCompat("v2:6:2.53.0:5.53.0:81:0:0:0"), 81);
        for (const char *bad : {"", "v1:6:2.53.0:5.53.0:73", "v2:6:2.53.0:5.53.0", "v2:6:2.53.0:5.53.0::0", "v2:6:2.53.0:5.53.0:x7:0", "v2:6:2.53.0:5.53.0:7777:0"})
            QCOMPARE(w::hexagonArchFromCompat(bad), -1);
    }

    // The request for each architecture (§15.3): only v81 takes the extra step; an unknown chip gets plain burst.
    void perfRequestTable()
    {
        QVERIFY(w::perfRequestForArch(81).topStateStep);
        QCOMPARE(std::string(w::perfRequestForArch(81).id), std::string("qualcomm:v81-genie-vote"));
        QVERIFY(!w::perfRequestForArch(73).topStateStep);
        QCOMPARE(std::string(w::perfRequestForArch(73).id), std::string("qualcomm:v73-burst"));
        QVERIFY(!w::perfRequestForArch(99).topStateStep);
        QVERIFY(!w::perfRequestForArch(-1).topStateStep);
    }

    void socTable()
    {
        QCOMPARE(w::hexagonArchForSoc("Snapdragon(R) X Elite - X1E78100 - Qualcomm(R) Hexagon(TM) NPU"), 73);
        QCOMPARE(w::hexagonArchForSoc("Snapdragon(R) X Plus - X1P42100 - Qualcomm(R) Hexagon(TM) NPU"), 73);
        QCOMPARE(w::hexagonArchForSoc("Snapdragon(R) X2 Elite Extreme - X2E94100"), 81);
        QCOMPARE(w::hexagonArchForSoc("Snapdragon 8cx Gen 3"), -1);   // an unknown chip is never guessed
        QCOMPARE(w::hexagonArchForSoc(""), -1);
    }

    // ---- the cache key (§5.2): each input changes it

    void cacheKeyChangesWithEachInput()
    {
        const QString base = qualcommCacheKey(baseInputs());
        QCOMPARE(base.size(), 64);
        QCOMPARE(qualcommCacheKey(baseInputs()), base);   // same inputs, same key
        QVERIFY(QRegularExpression(QStringLiteral("^[0-9a-f]{64}$")).match(base).hasMatch());

        const auto changed = [&](auto edit) {
            QualcommCacheKeyInputs in = baseInputs();
            edit(in);
            return qualcommCacheKey(in);
        };
        QSet<QString> keys{base};
        keys << changed([](auto &i) { i.arch = 81; });
        keys << changed([](auto &i) { i.socName += QLatin1Char('x'); });
        keys << changed([](auto &i) { i.driverVersion = QStringLiteral("30.0.228.10000"); });
        keys << changed([](auto &i) { i.ortVersion = QStringLiteral("1.30.1"); });
        keys << changed([](auto &i) { i.providerVersion = QStringLiteral("2.9.1"); });
        keys << changed([](auto &i) { i.qairtVersion = QStringLiteral("2.54.0"); });
        keys << changed([](auto &i) { i.runtimeDigest = QStringLiteral("ab"); });
        keys << changed([](auto &i) { i.modelDigest = QStringLiteral("bc"); });
        QCOMPARE(keys.size(), 9);   // all nine different
    }

    void cacheKeyInputsCantRunTogether()
    {
        QualcommCacheKeyInputs a = baseInputs();
        QualcommCacheKeyInputs b = baseInputs();
        a.ortVersion = QStringLiteral("1.30");
        a.providerVersion = QStringLiteral(".0");
        b.ortVersion = QStringLiteral("1.3");
        b.providerVersion = QStringLiteral("0.0");
        QVERIFY(qualcommCacheKey(a) != qualcommCacheKey(b));
    }

    void modelDigestFollowsThePinsOnly()
    {
        LoadedModel m;
        m.name = QStringLiteral("resnet50-w8a8");
        m.files = {pin(QStringLiteral("resnet50.onnx"), "onnx bytes"), pin(QStringLiteral("resnet50.data"), "weights"),
                   pin(QStringLiteral("check.json"), "{\"class\":1}"), pin(QStringLiteral("check-input.bin"), "image")};
        const QString d1 = qualcommModelDigest(m);
        QCOMPARE(d1.size(), 64);
        // The check files aren't part of the model, and the order the manifest lists files in doesn't matter.
        LoadedModel other = m;
        other.files[2] = pin(QStringLiteral("check.json"), "{\"class\":2}");
        std::swap(other.files[0], other.files[1]);
        QCOMPARE(qualcommModelDigest(other), d1);
        // A model file's pin, or its size, changes it.
        other = m;
        other.files[1].sha256 = QString(64, QLatin1Char('b'));
        QVERIFY(qualcommModelDigest(other) != d1);
        other = m;
        other.files[0].size += 1;
        QVERIFY(qualcommModelDigest(other) != d1);
        // Nothing is read from the disk: a model whose folder doesn't exist has a digest all the same.
        m.dir = QStringLiteral("/no/such/folder");
        QCOMPARE(qualcommModelDigest(m), d1);
        // No model file, or a pin that isn't 64 lower-case hex characters, has none (the engine then refuses).
        LoadedModel none;
        none.name = QStringLiteral("x");
        none.files = {pin(QStringLiteral("check.json"), "{}")};
        QVERIFY(qualcommModelDigest(none).isEmpty());
        QVERIFY(qualcommModelDigest(LoadedModel{}).isEmpty());
        other = m;
        other.files[0].sha256 = QStringLiteral("ABC");
        QVERIFY(qualcommModelDigest(other).isEmpty());
        other = m;
        other.files[0].sha256 = QString(64, QLatin1Char('A'));
        QVERIFY(qualcommModelDigest(other).isEmpty());
    }

    // ---- the model copies (S1)

    void aModelIsCopiedIntoTheAdministratorOnlyTreeAndVerifiedThere()
    {
        QTemporaryDir root;
        SrcModel s;
        makeSource(s, QStringLiteral("resnet50-w8a8"), "onnx bytes", QByteArray(3 << 20, 'w'));
        FakeSecurity host;
        const StagedModel st = stageQualcommModel(&host, root.path(), s.model);
        QVERIFY2(st.ok, qPrintable(st.error));
        QVERIFY(st.model.dir.startsWith(qualcommStageRoot(root.path()) + QLatin1Char('/')));
        QVERIFY(st.model.path.endsWith(QStringLiteral("/m.onnx")));
        QVERIFY(st.model.dir != s.model.dir);
        for (const PinnedFile &f : s.model.files) {
            QFile a(s.dir.filePath(f.name)), b(st.model.dir + QLatin1Char('/') + f.name);
            QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
            QCOMPARE(b.readAll(), a.readAll());
        }
        QVERIFY(verifyQualcommStageFolder(&host, root.path(), s.model).isEmpty());
        // The user's file is changed (same size) after the copy: the copy is what the worker gets, and it is still the pinned one.
        QVERIFY(writeFile(s.dir.filePath(QStringLiteral("m.onnx")), "onnx BYTES"));
        const StagedModel again = stageQualcommModel(&host, root.path(), s.model);
        QVERIFY2(again.ok, qPrintable(again.error));   // the copy still matches the pin, so the source isn't even read
        QFile c(again.model.path);
        QVERIFY(c.open(QIODevice::ReadOnly));
        QCOMPARE(c.readAll(), QByteArray("onnx bytes"));
    }

    void aSourceThatIsNotThePinnedFileIsRefused()
    {
        QTemporaryDir root;
        // Same size, other bytes.
        {
            SrcModel s;
            makeSource(s, QStringLiteral("m1"), "onnx bytes", "weights");
            QVERIFY(writeFile(s.dir.filePath(QStringLiteral("m.onnx")), "onnx BYTES"));
            const StagedModel st = stageQualcommModel(nullptr, root.path(), s.model);
            QVERIFY(!st.ok);
            QVERIFY2(st.error.contains(QLatin1String("has changed")), qPrintable(st.error));
            QVERIFY(!QFileInfo::exists(qualcommStageDir(s.model, root.path()) + QStringLiteral("/m.onnx")));
            QVERIFY(!QFileInfo::exists(qualcommStageDir(s.model, root.path()) + QStringLiteral("/m.onnx.part")));
        }
        // Longer (a file that grew), shorter, missing.
        for (const char *what : {"longer", "shorter", "missing"}) {
            SrcModel s;
            makeSource(s, QStringLiteral("m2"), "onnx bytes", "weights");
            const QString p = s.dir.filePath(QStringLiteral("m.data"));
            if (QLatin1String(what) == QLatin1String("missing"))
                QVERIFY(QFile::remove(p));
            else
                QVERIFY(writeFile(p, QLatin1String(what) == QLatin1String("longer") ? QByteArray("weights, and more") : QByteArray("wei")));
            const StagedModel st = stageQualcommModel(nullptr, root.path(), s.model);
            QVERIFY2(!st.ok, what);
            QVERIFY2(!st.error.isEmpty(), what);
        }
    }

    void aSourceThatIsALinkIsRefused()
    {
        QTemporaryDir root;
        SrcModel s;
        makeSource(s, QStringLiteral("m3"), "onnx bytes", "weights");
        QTemporaryDir elsewhere;
        QVERIFY(writeFile(elsewhere.filePath(QStringLiteral("real.onnx")), "onnx bytes"));   // the right bytes, behind a link
        QVERIFY(QFile::remove(s.model.path));
        if (!sb::testing::makeFileLink(elsewhere.filePath(QStringLiteral("real.onnx")), s.model.path))
            QSKIP("this platform won't make a file link here");
        const StagedModel st = stageQualcommModel(nullptr, root.path(), s.model);
        QVERIFY(!st.ok);
        QVERIFY2(st.error.contains(QLatin1String("link")), qPrintable(st.error));
        QVERIFY(!QFileInfo::exists(qualcommStageDir(s.model, root.path()) + QStringLiteral("/m.onnx")));
    }

    void aDamagedCopyIsReplacedFromTheSourceAndALinkInTheTreeIsNeverWrittenThrough()
    {
        QTemporaryDir root;
        SrcModel s;
        makeSource(s, QStringLiteral("m4"), "onnx bytes", "weights");
        StagedModel st = stageQualcommModel(nullptr, root.path(), s.model);
        QVERIFY(st.ok);
        // The copy is changed in place (same size): the next start re-hashes it and copies again.
        QVERIFY(writeFile(st.model.dir + QStringLiteral("/m.data"), "WEIGHTS"));
        st = stageQualcommModel(nullptr, root.path(), s.model);
        QVERIFY2(st.ok, qPrintable(st.error));
        {
            QFile f(st.model.dir + QStringLiteral("/m.data"));
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), QByteArray("weights"));
        }   // closed: Windows can't delete a file somebody holds open
        // A link put where a copy goes is removed as a link; what it points to is left alone.
        QTemporaryDir elsewhere;
        QVERIFY(writeFile(elsewhere.filePath(QStringLiteral("victim")), "precious"));
        QVERIFY(QFile::remove(st.model.dir + QStringLiteral("/m.data")));
        if (!sb::testing::makeFileLink(elsewhere.filePath(QStringLiteral("victim")), st.model.dir + QStringLiteral("/m.data")))
            QSKIP("this platform won't make a file link here");
        st = stageQualcommModel(nullptr, root.path(), s.model);
        QVERIFY2(st.ok, qPrintable(st.error));
        QVERIFY(!QFileInfo(st.model.dir + QStringLiteral("/m.data")).isSymLink());
        QFile v(elsewhere.filePath(QStringLiteral("victim")));
        QVERIFY(v.open(QIODevice::ReadOnly));
        QCOMPARE(v.readAll(), QByteArray("precious"));
        // A file nobody listed is cleared out of the folder.
        QVERIFY(writeFile(st.model.dir + QStringLiteral("/stray.bin"), "x"));
        st = stageQualcommModel(nullptr, root.path(), s.model);
        QVERIFY(!QFileInfo::exists(st.model.dir + QStringLiteral("/stray.bin")));
    }

    void stopEndsTheCopy()
    {
        QTemporaryDir root;
        SrcModel s;
        makeSource(s, QStringLiteral("m5"), "onnx bytes", QByteArray(9 << 20, 'w'));
        int polls = 0;
        const StagedModel st = stageQualcommModel(nullptr, root.path(), s.model, [&] { return ++polls > 3; });
        QVERIFY(!st.ok);
        QVERIFY(st.stopped);
        QVERIFY(!QFileInfo::exists(qualcommStageDir(s.model, root.path()) + QStringLiteral("/m.data.part")));
    }

    void theModelFolderIsCheckedAndOldPinsArePruned()
    {
        QTemporaryDir root;
        SrcModel s;
        makeSource(s, QStringLiteral("m6"), "onnx bytes", "weights");
        FakeSecurity host;
        QVERIFY(stageQualcommModel(&host, root.path(), s.model).ok);
        // Wrong permissions on the models' folder: refused, with the chain's own words, and nothing is copied in.
        SecurityInfo foreign = FakeSecurity::good(false);
        foreign.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        host.info[QDir::cleanPath(qualcommStageRoot(root.path()))] = foreign;
        QVERIFY(!verifyQualcommStageFolder(&host, root.path(), s.model).isEmpty());
        const StagedModel bad = stageQualcommModel(&host, root.path(), s.model);
        QVERIFY(!bad.ok);
        QVERIFY2(bad.error.contains(QLatin1String("wrong permissions")), qPrintable(bad.error));
        host.info.remove(QDir::cleanPath(qualcommStageRoot(root.path())));
        // An older pin's folder, a loose file and a link under the models folder go; the current copy stays.
        const QString keep = qualcommStageDir(s.model, root.path());
        QVERIFY(QDir().mkpath(qualcommStageRoot(root.path()) + QStringLiteral("/m6-0123456789abcdef")));
        QVERIFY(writeFile(qualcommStageRoot(root.path()) + QStringLiteral("/loose.bin"), "x"));
        QTemporaryDir outside;
        if (!sb::testing::makeDirLink(outside.path(), qualcommStageRoot(root.path()) + QStringLiteral("/linked")))
            QSKIP("this platform won't make a directory link here");
        QCOMPARE(pruneQualcommStaging(root.path(), {keep}), 3);
        QVERIFY(QFileInfo::exists(keep + QStringLiteral("/m.onnx")));
        QVERIFY(QFileInfo::exists(outside.path()));
    }

    void removeDeletesNothingBelowALinkedFolder()
    {
        // Syntheon's folder, or the npu-cache folder, is a link to somewhere else: nothing below it is deleted, whatever the models
        // folder holds, and the answer says why.
        for (const char *which : {"base", "cache"}) {
            QTemporaryDir root;
            QTemporaryDir elsewhere;
            const QString victim = elsewhere.filePath(QStringLiteral("models/keep/precious.bin"));
            QVERIFY(writeFile(victim, "mine"));
            if (QLatin1String(which) == QLatin1String("base")) {
                if (!sb::testing::makeDirLink(elsewhere.path(), syntheonBase(root.path())))
                    QSKIP("this platform won't make a directory link here");
            } else {
                QVERIFY(QDir().mkpath(syntheonBase(root.path())));
                if (!sb::testing::makeDirLink(elsewhere.path(), machineNpuCacheRoot(root.path())))
                    QSKIP("this platform won't make a directory link here");
            }
            QString why;
            QVERIFY2(!removeQualcommStaging(nullptr, root.path(), &why), which);
            QVERIFY2(why.contains(QLatin1String("is a link")), qPrintable(why));
            QVERIFY2(QFileInfo::exists(victim), which);
        }
    }

    void removeClearsTheCopiesToo()
    {
        QTemporaryDir root;
        SrcModel s;
        makeSource(s, QStringLiteral("m7"), "onnx bytes", "weights");
        FakeSecurity host;
        QVERIFY(stageQualcommModel(&host, root.path(), s.model).ok);
        QVERIFY(QFileInfo(qualcommStageRoot(root.path())).isDir());
        QString why;
        // Permissions that aren't right: nothing is deleted with elevated rights, and it says so.
        SecurityInfo foreign = FakeSecurity::good(false);
        foreign.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        host.info[QDir::cleanPath(qualcommStageRoot(root.path()))] = foreign;
        QVERIFY(!removeQualcommStaging(&host, root.path(), &why));
        QVERIFY(!why.isEmpty());
        QVERIFY(QFileInfo(qualcommStageRoot(root.path())).isDir());
        host.info.remove(QDir::cleanPath(qualcommStageRoot(root.path())));
        QVERIFY(removeQualcommStaging(&host, root.path(), &why));
        QVERIFY(!QFileInfo::exists(qualcommStageRoot(root.path())));
        QVERIFY(removeQualcommStaging(&host, root.path(), &why));   // nothing there is fine
        // The compile cache is left alone: it isn't a model copy.
        QVERIFY(prepareQualcommCacheFolder(nullptr, root.path(), &why));
        QVERIFY(removeQualcommStaging(&host, root.path(), &why));
        QVERIFY(QFileInfo(qualcommCacheDir(root.path())).isDir());
    }

    void runtimeDigestFollowsThePinnedFiles()
    {
        QVERIFY(qualcommRuntimeDigest(nullptr).isEmpty());
        RuntimePin pin;
        pin.vendor = NpuVendor::Qualcomm;
        const auto file = [](const char *name, const char *sha) { return RuntimeFile{0, name, name, sha, 10}; };
        pin.files = {file("qnn/onnxruntime.dll", "01"), file("qnn/onnxruntime_providers_qnn.dll", "02"), file("qnn/QnnHtp.dll", "03"),
                     file("qnn/QnnHtpPrepare.dll", "04"), file("qnn/QnnSystem.dll", "05"), file("qnn/libQnnHtpV73Skel.so", "06")};
        const QString d1 = qualcommRuntimeDigest(&pin);
        QCOMPARE(d1.size(), 64);
        RuntimePin changed = pin;
        changed.files[2].sha256 = QStringLiteral("33");   // QnnHtp.dll differs: a different QAIRT build
        QVERIFY(qualcommRuntimeDigest(&changed) != d1);
        changed = pin;
        changed.files[5].sha256 = QStringLiteral("66");   // a file that doesn't decide the compile: not part of it
        QCOMPARE(qualcommRuntimeDigest(&changed), d1);
        changed = pin;
        changed.files.removeAt(1);                        // the provider isn't listed: no digest, so no cache
        QVERIFY(qualcommRuntimeDigest(&changed).isEmpty());
    }

    void realPinListsTheFilesTheDigestNeeds()
    {
        // The shipped Windows ARM64 pin must carry every file the digest hashes (on any OS: the table is data).
        const RuntimePin *pin = runtimePinFor(NpuVendor::Qualcomm, QStringLiteral("windows"), QStringLiteral("arm64"));
        QVERIFY(pin);
        QCOMPARE(qualcommRuntimeDigest(pin).size(), 64);
    }

    // ---- the cache folder (N2) and its pruning

    void cacheFolderIsMadeAndVerified()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        FakeSecurity host;
        QString why;
        QVERIFY2(prepareQualcommCacheFolder(&host, root.path(), &why), qPrintable(why));
        QVERIFY(QFileInfo(qualcommCacheDir(root.path())).isDir());
        QVERIFY(verifyQualcommCacheFolder(&host, root.path()).isEmpty());
        QCOMPARE(qualcommCacheFile(QStringLiteral("abc"), root.path()), qualcommCacheDir(root.path()) + QStringLiteral("/abc.onnx"));
        // Without a permission model (Linux, tests) the folders are only made.
        QTemporaryDir root2;
        QVERIFY(prepareQualcommCacheFolder(nullptr, root2.path(), &why));
        QVERIFY(verifyQualcommCacheFolder(nullptr, root2.path()).isEmpty());
    }

    void cacheFolderWithWrongPermissionsIsRefusedEveryTime()
    {
        QTemporaryDir root;
        FakeSecurity host;
        QString why;
        QVERIFY(prepareQualcommCacheFolder(&host, root.path(), &why));
        // Someone gives Users write access to npu-cache after it was made: the next check says so.
        SecurityInfo loose = FakeSecurity::good(true);
        loose.aces << AceInfo{QStringLiteral("S-1-5-32-545"), 0x2, true};
        host.info[QDir::cleanPath(machineNpuCacheRoot(root.path()))] = loose;
        QVERIFY(!verifyQualcommCacheFolder(&host, root.path()).isEmpty());
        QVERIFY(!prepareQualcommCacheFolder(&host, root.path(), &why));
        QVERIFY(!why.isEmpty());
        // The qualcomm folder itself, owned by someone else.
        host.info[QDir::cleanPath(machineNpuCacheRoot(root.path()))] = FakeSecurity::good(true);
        SecurityInfo foreign = FakeSecurity::good(false);
        foreign.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        host.info[QDir::cleanPath(qualcommCacheDir(root.path()))] = foreign;
        QVERIFY(!verifyQualcommCacheFolder(&host, root.path()).isEmpty());
    }

    void cacheFolderThatIsALinkIsRefused()
    {
        QTemporaryDir root;
        QTemporaryDir elsewhere;
        QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("Syntheon"))));
        if (!sb::testing::makeDirLink(elsewhere.path(), root.filePath(QStringLiteral("Syntheon/npu-cache"))))
            QSKIP("this platform won't make a directory link here");
        QString why;
        QVERIFY(!prepareQualcommCacheFolder(nullptr, root.path(), &why));
        QVERIFY(why.contains(QLatin1String("link")));
        QVERIFY(QDir(elsewhere.path()).isEmpty());   // nothing was made through the link
    }

    void pruneKeepsOnlyTheCurrentKeys()
    {
        QTemporaryDir root;
        QString why;
        QVERIFY(prepareQualcommCacheFolder(nullptr, root.path(), &why));
        const QString dir = qualcommCacheDir(root.path());
        for (const char *name : {"keep1.onnx", "keep2.onnx", "old.onnx", "other-chip.onnx", "half.onnx.tmp", "notes.txt"})
            QVERIFY(writeFile(dir + QLatin1Char('/') + QLatin1String(name), "x"));
        QVERIFY(QDir().mkpath(dir + QStringLiteral("/folder")));
        QVERIFY(writeFile(dir + QStringLiteral("/folder/inner.onnx"), "x"));
        QTemporaryDir outside;
        QVERIFY(writeFile(outside.filePath(QStringLiteral("target.onnx")), "precious"));
        if (!sb::testing::makeFileLink(outside.filePath(QStringLiteral("target.onnx")), dir + QStringLiteral("/linked.onnx")))
            QSKIP("this platform won't make a file link here");

        QCOMPARE(pruneQualcommCache(root.path(), {QStringLiteral("keep1"), QStringLiteral("keep2")}), 5);
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/keep1.onnx")));
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/keep2.onnx")));
        for (const char *gone : {"old.onnx", "other-chip.onnx", "half.onnx.tmp", "notes.txt", "linked.onnx"})
            QVERIFY2(!QFileInfo(dir + QLatin1Char('/') + QLatin1String(gone)).exists() && !QFileInfo(dir + QLatin1Char('/') + QLatin1String(gone)).isSymLink(), gone);
        // A folder isn't Syntheon's to delete, and a link's target is never touched.
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/folder/inner.onnx")));
        QVERIFY(QFileInfo::exists(outside.filePath(QStringLiteral("target.onnx"))));
    }

    // ---- what the person reads when the worker ends

    void workerExitTexts()
    {
        QCOMPARE(qualcommWorkerExitText(int(0xC0000409), true), QStringLiteral("The Qualcomm runtime stopped unexpectedly (0xC0000409)"));
        QCOMPARE(qualcommWorkerExitText(int(0xC0000409), false), QStringLiteral("The Qualcomm runtime stopped unexpectedly (0xC0000409)"));
        QCOMPARE(qualcommWorkerExitText(int(0xC0000005), false), QStringLiteral("The Qualcomm runtime stopped unexpectedly (0xC0000005)"));
        QVERIFY(qualcommWorkerExitText(1, false).contains(QLatin1String("failure")));
        QVERIFY(qualcommWorkerExitText(2, false).contains(QLatin1String("protocol")));
        QVERIFY(qualcommWorkerExitText(3, false).contains(QLatin1String("connection")));
        QCOMPARE(qualcommWorkerExitText(42, false), QStringLiteral("The Qualcomm runtime stopped unexpectedly (exit code 42)"));
        QVERIFY(qualcommWorkerExitText(6, true).startsWith(QLatin1String("The Qualcomm runtime stopped unexpectedly")));
    }
};

QTEST_GUILESS_MAIN(TestNpuQualcomm)
#include "tst_npu_qualcomm.moc"
