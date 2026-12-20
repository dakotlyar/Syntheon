// SPDX-License-Identifier: GPL-3.0-or-later
// The AMD NPU path's pure parts (Phase 4e): the provider's operator report and the placement check, the LLM's fixed prompt and
// its window rules with 15 prompt tokens. Nothing here needs an NPU or the worker; the real runs are the AMD laptop's.
#include "core/result.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/amd_cache.h"
#include "tests/npu/engine/amd_power.h"
#include "tests/npu/engine/engine.h"
#include "tests/npu/engine/qualcomm_cache.h"
#include "tests/npu/engine/qualcomm_engine.h"
#include "tests/npu/formula_v2.h"
#include "tests/npu/models/pack_fetcher.h"
#include "tests/npu/models/packs.h"
#include "tests/npu/runtime/deb_archive.h"
#include "tests/npu/runtime/runtime_installer.h"
#include "tests/npu/runtime/runtime_pins.h"
#include "tests/npu/worker/amd_rules.h"
#include "tests/npu/worker/llm_window.h"

#include <QCryptographicHash>
#include <cmath>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

using namespace sb::npu;

namespace w = sb::npu::worker;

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

// What xrt-smi printed on the AMD test laptop (spike S-A4), with the colour codes the tool writes and the trailing spaces.
const QString kExamineDefault = QStringLiteral(
    "\n--------------------------------\n[0066:00:01.1] : NPU Strix Halo\n--------------------------------\n"
    "Platform\n  Name                   : NPU Strix Halo \n  Power Mode             : \x1b[32mDefault\x1b[0m \n  Total Columns          : 8 \n\n"
    "Estimated Power          : N/A\n\n");

QString examineWith(const QString &mode)
{
    QString t = kExamineDefault;
    return t.replace(QLatin1String("Default"), mode);
}

// A pretend xrt-smi: it keeps a power mode and answers the two commands the controller uses, the way the real tool's text reads.
struct FakeXrt {
    QString mode = QStringLiteral("Default");
    QStringList calls;
    bool refuseSet = false;      // configure prints something else and leaves the mode alone
    bool noModeLine = false;     // examine prints nothing useful
    bool timeOut = false;
    bool notStarted = false;
    CommandRunner runner()
    {
        return [this](const QString &, const QStringList &args, int) {
            CommandResult r;
            calls << args.join(QLatin1Char(' '));
            if (notStarted)
                return r;
            r.started = true;
            r.exitCode = 0;
            if (timeOut) {
                r.timedOut = true;
                return r;
            }
            if (args.value(0) == QLatin1String("examine")) {
                r.output = noModeLine ? QStringLiteral("Error: no device\n") : examineWith(mode);
            } else if (args.value(0) == QLatin1String("configure") && args.value(1) == QLatin1String("--pmode")) {
                if (refuseSet) {
                    r.output = QStringLiteral("Error: permission denied\n");
                } else {
                    const QString m = args.value(2);
                    mode = m.left(1).toUpper() + m.mid(1);
                    r.output = QStringLiteral("\nPower mode is set to %1 \n\n").arg(m);
                }
            }
            return r;
        };
    }
};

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

    QTemporaryDir m_root;
    QString xrtPath() const { return m_root.filePath(QStringLiteral("Windows/System32/AMD/xrt-smi.exe")); }
    QString marker() const { return amdPowerMarkerPath(m_root.path()); }

private slots:
    void init()
    {
        QVERIFY(m_root.isValid());
        QDir(m_root.path()).removeRecursively();
        QDir().mkpath(m_root.path());
        QVERIFY(writeFile(xrtPath(), "not the real tool"));
    }


    // ---- detection: the chip and the driver (Phase 4e §2)

    void theChipGeneration()
    {
        QCOMPARE(amdChipReason(QStringLiteral("1022:17f0"), QString()), NaReason::None);        // XDNA 2: Strix, Krackan, Strix Halo
        QCOMPARE(amdChipReason(QStringLiteral("1022:17F0"), QString()), NaReason::None);
        QCOMPARE(amdChipReason(QStringLiteral("1022:1502"), QString()), NaReason::UnsupportedChip);   // Phoenix, Hawk Point
        QCOMPARE(amdChipReason(QStringLiteral("1022:1234"), QString()), NaReason::UnsupportedChip);
        QCOMPARE(amdChipReason(QStringLiteral("1022:0000"), QString()), NaReason::None);        // not known: not judged
        QCOMPARE(amdChipReason(QString(), QString()), NaReason::None);
        QCOMPARE(reasonString(NaReason::UnsupportedChip, {QStringLiteral("AMD")}), QStringLiteral("This AMD NPU isn't supported yet"));
    }

    void theDriverIsComparedAsFourIntegers()
    {
        const QString ok = QStringLiteral("1022:17f0");
        QCOMPARE(amdChipReason(ok, QStringLiteral("32.0.20102.4480")), NaReason::None);   // exactly the tested one
        QCOMPARE(amdChipReason(ok, QStringLiteral("32.0.20102.4481")), NaReason::None);
        QCOMPARE(amdChipReason(ok, QStringLiteral("32.0.20103.1")), NaReason::None);      // a later build number wins over a bigger last part
        QCOMPARE(amdChipReason(ok, QStringLiteral("32.1.0.0")), NaReason::None);
        QCOMPARE(amdChipReason(ok, QStringLiteral("33.0.0.0")), NaReason::None);
        QCOMPARE(amdChipReason(ok, QStringLiteral("32.0.20102.4479")), NaReason::DriverTooOld);
        QCOMPARE(amdChipReason(ok, QStringLiteral("32.0.20101.9999")), NaReason::DriverTooOld);
        QCOMPARE(amdChipReason(ok, QStringLiteral("31.9.99999.99999")), NaReason::DriverTooOld);
        // AMD's own spelling of the minimum is never parsed: it isn't four parts of the same kind, so it isn't judged either way.
        QCOMPARE(amdChipReason(ok, QStringLiteral("32.0.201")), NaReason::None);
        QCOMPARE(amdChipReason(ok, QStringLiteral("not a version")), NaReason::None);
        int v[4];
        QVERIFY(parseFourPartVersion(QStringLiteral("32.0.20102.4480"), v));
        QCOMPARE(v[2], 20102);
        QVERIFY(!parseFourPartVersion(QStringLiteral("32.0.201.448.1"), v));
        QVERIFY(!parseFourPartVersion(QStringLiteral("32.0.x.448"), v));
        const QString text = reasonString(NaReason::DriverTooOld, {QStringLiteral("AMD"), amdMinimumDriverAmdForm(), amdMinimumDriverWindowsForm()});
        QCOMPARE(text, QStringLiteral("Update the AMD NPU driver to 32.0.201.448 (Windows shows it as 32.0.20102.4480) or newer, from AMD or your PC maker"));
    }

    void detectGivesTheChipAndDriverReasonBeforeAnyRuntimeIsLookedFor()
    {
        const auto snapshot = [](const QString &pci, const QString &driverVersion) {
            QJsonObject npu{{QStringLiteral("name"), QStringLiteral("AMD NPU")},
                            {QStringLiteral("vendor"), QStringLiteral("AMD")},
                            {QStringLiteral("driver"), QStringLiteral("IpuMcdmDriver")},
                            {QStringLiteral("driver_version"), driverVersion},
                            {QStringLiteral("pci_id"), pci}};
            sb::SystemSnapshot s;
            s.data.insert(QStringLiteral("npus"), QJsonArray{npu});
            return s;
        };
        QTemporaryDir root;
        // a PC whose host is fine, so what is left to say is about the chip, the driver and the runtime
        setHostProbeForTest(qint64(2) << 30, QStringLiteral("2.39"));
        QVERIFY(writeFile(root.filePath(QStringLiteral("usr/lib/x86_64-linux-gnu/libncurses.so.6")), "x"));
        const auto restore = qScopeGuard([] { setHostProbeForTest(-2, QString()); });
        QCOMPARE(detect(snapshot(QStringLiteral("1022:1502"), QStringLiteral("32.0.20102.4480")), root.path()).reason, NaReason::UnsupportedChip);
#if defined(Q_OS_WIN)
        QCOMPARE(detect(snapshot(QStringLiteral("1022:17f0"), QStringLiteral("32.0.20000.1")), root.path()).reason, NaReason::DriverTooOld);
#else
        // Linux's amdxdna has its own version numbers, which aren't judged
        QCOMPARE(detect(snapshot(QStringLiteral("1022:17f0"), QStringLiteral("32.0.20000.1")), root.path()).reason, NaReason::RuntimeMissing);
#endif
        const NpuDetect good = detect(snapshot(QStringLiteral("1022:17f0"), QStringLiteral("32.0.20102.4480")), root.path());
        QCOMPARE(good.vendor, NpuVendor::Amd);
        QCOMPARE(good.reason, NaReason::RuntimeMissing);   // nothing of Syntheon's own installed under this folder; no Ryzen AI search
    }

    // ---- the runtime pin

    void theRuntimePinIsAMDsDeploymentPackage()
    {
        const RuntimePin *p = runtimePinFor(NpuVendor::Amd, QStringLiteral("windows"), QStringLiteral("x86_64"));
        QVERIFY(p);
        QCOMPARE(p->version, QStringLiteral("1.9.0"));
        QCOMPARE(p->engineDir, QStringLiteral("ryzenai"));
        QCOMPARE(p->archives.size(), 1);
        QCOMPARE(p->archives.at(0).url, QStringLiteral("https://download.amd.com/opendownload/RyzenAI/1.9.0/RyzenAI_Deployment.1.9.0.nupkg"));
        QCOMPARE(p->archives.at(0).sha256, QStringLiteral("b96db85a612f8ac5579a6684ef8f254b27c6e181df3ab6d86bc98f2c97ffc3e9"));
        QCOMPARE(p->archives.at(0).size, qint64(289269284));
        QCOMPARE(p->archives.at(0).format, QStringLiteral("zip"));
        QCOMPARE(p->files.size(), 14);   // 12 libraries, vaip_config.json and AMD's licence line
        QStringList names;
        for (const RuntimeFile &f : p->files) {
            QVERIFY(f.installPath.startsWith(QLatin1String("ryzenai/")));
            names << f.installPath;
        }
        QVERIFY(names.contains(QStringLiteral("ryzenai/onnxruntime_vitisai_ep.dll")));
        QVERIFY(names.contains(QStringLiteral("ryzenai/vaip_config.json")));
        // What the spike showed isn't needed stays out.
        QVERIFY(!names.contains(QStringLiteral("ryzenai/dyn_bins.dll")));
        QVERIFY(!names.contains(QStringLiteral("ryzenai/vitis-ai-runtime.dll")));
        QVERIFY(!runtimePinFor(NpuVendor::Amd, QStringLiteral("windows"), QStringLiteral("arm64")));
        QVERIFY(!amdRuntimeDigest(p).isEmpty());
    }

    // ---- the compile cache's name

    void everyInputChangesTheCacheKey()
    {
        AmdCacheKeyInputs base;
        base.pciId = QStringLiteral("1022:17f0");
        base.deviceName = QStringLiteral("AMD NPU");
        base.driverVersion = QStringLiteral("32.0.20102.4480");
        base.ortVersion = QStringLiteral("1.30.0");
        base.runtimeId = QStringLiteral("ryzenai-1.9.0");
        base.runtimeDigest = QStringLiteral("rd");
        base.modelDigest = QStringLiteral("md");
        const QString key = amdCacheKey(base);
        QCOMPARE(key.size(), 64);
        QCOMPARE(amdCacheKey(base), key);
        const auto other = [&](auto change) {
            AmdCacheKeyInputs i = base;
            change(i);
            return amdCacheKey(i);
        };
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.pciId = QStringLiteral("1022:1502"); }) != key);
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.deviceName = QStringLiteral("x"); }) != key);
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.driverVersion = QStringLiteral("32.0.20102.4481"); }) != key);
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.ortVersion = QStringLiteral("1.30.1"); }) != key);
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.runtimeId = QStringLiteral("ryzenai-1.9.1"); }) != key);
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.runtimeDigest = QStringLiteral("rd2"); }) != key);
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.modelDigest = QStringLiteral("md2"); }) != key);
        // Inputs can't run together: "ab"+"c" is not "a"+"bc".
        QVERIFY(other([](AmdCacheKeyInputs &i) { i.deviceName = QStringLiteral("AMD NPU1022"); i.pciId = QStringLiteral(":17f0"); }) != key);
    }

    // Both OSes' real pins give a runtime digest and, from it, a non-empty cache key (Linux's list is .so files, not DLLs).
    void everyOsPinGivesTheCacheKeyItNeeds()
    {
        const RuntimePin *win = runtimePinFor(NpuVendor::Amd, QStringLiteral("windows"), QStringLiteral("x86_64"));
        const RuntimePin *lin = runtimePinFor(NpuVendor::Amd, QStringLiteral("linux"), QStringLiteral("x86_64"), QStringLiteral("ubuntu24"));
        QVERIFY(win && lin);
        const QString dw = amdRuntimeDigest(win), dl = amdRuntimeDigest(lin);
        QCOMPARE(dw.size(), 64);
        QCOMPARE(dl.size(), 64);
        QVERIFY(dw != dl);
        QCOMPARE(dw, QStringLiteral("c295455948679e5c718a46caddfef58a383a39eeec313558bd9c7633db0de400"));   // Windows: the same rule as before, so the same digest
        for (const RuntimePin *pin : {win, lin}) {
            AmdCacheKeyInputs in;
            in.pciId = QStringLiteral("1022:17f0");
            in.deviceName = QStringLiteral("AMD XDNA NPU");
            in.ortVersion = QStringLiteral("1.30.0");
            in.runtimeId = pin->folderName();
            in.runtimeDigest = amdRuntimeDigest(pin);
            in.modelDigest = QStringLiteral("md");
            QCOMPARE(amdCacheKey(in).size(), 64);
        }
    }

    void theCacheFolderIsPrunedToTheKeysInUse()
    {
        const QString dir = amdCacheDir(m_root.path());
        QVERIFY(prepareAmdCacheFolder(nullptr, m_root.path(), nullptr));
        QVERIFY(writeFile(dir + QStringLiteral("/keep/vitisai_ep_report.json"), "{}"));
        QVERIFY(writeFile(dir + QStringLiteral("/old/context.json"), "{}"));
        QVERIFY(writeFile(dir + QStringLiteral("/stray.txt"), "x"));
        QCOMPARE(pruneAmdCache(m_root.path(), {QStringLiteral("keep")}), 2);
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/keep/vitisai_ep_report.json")));
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/old")));
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/stray.txt")));
    }

    // ---- scoring (the project owner's decision, article 4): an AMD NPU total over classify and the LLM, a half each

private:
    static sb::TestResult amdResult(double classify, double llm, sb::Status detect = sb::Status::NotAvailable,
                                    const QString &detectReason = sb::npu::kAmdNoDetectReason, bool basis = true)
    {
        sb::TestResult r;
        r.testId = QStringLiteral("npu");
        r.testVersion = 2;
        r.formulaVersion = 2;
        r.status = sb::Status::Ok;
        r.metrics.append({QStringLiteral("classify.imgs"), QStringLiteral("classify"), QStringLiteral("c"), classify, QStringLiteral("img/s"), sb::Direction::HigherIsBetter, true});
        r.metrics.append({QStringLiteral("llm.tps"), QStringLiteral("llm"), QStringLiteral("l"), llm, QStringLiteral("tok/s"), sb::Direction::HigherIsBetter, true});
        r.metrics.append({QStringLiteral("llm.rate_basis"), {}, QStringLiteral("b"), QStringLiteral("decode"), {}, sb::Direction::Neutral, false});
        if (basis)
            r.metrics.append({QStringLiteral("npu.score_basis"), {}, QStringLiteral("b"), QStringLiteral("2_of_3"), {}, sb::Direction::Neutral, false});
        r.subResults = {{QStringLiteral("classify"), sb::Status::Ok, {}, {}}, {QStringLiteral("detect"), detect, detectReason, {}}, {QStringLiteral("llm"), sb::Status::Ok, {}, {}}};
        return r;
    }

private slots:
    void anAmdResultHasATwoPartTotalWithTheApprovedAnchors()
    {
        // The Windows laptop's numbers: classify 404.9 img/s, LLM 54.6 tok/s (the anchors are 1350.65 and 55.947).
        sb::TestResult w = amdResult(404.9, 54.6);
        sb::ScoreBreakdown b = formula_v2::score(w);
        QVERIFY(b.total);
        QCOMPARE(b.subScores.size(), 2);
        QCOMPARE(b.subScores.value(QStringLiteral("classify")), 300.0);
        QCOMPARE(b.subScores.value(QStringLiteral("llm")), 976.0);
        const double expectedWin = std::round(1000.0 * std::sqrt(404.9 / 1350.65 * 54.6 / 55.947));
        QCOMPARE(*b.total, expectedWin);
        qInfo() << "AMD two-part total, Windows-like:" << *b.total;
        // The Linux laptop's: about 290 img/s and 57 tok/s.
        sb::TestResult l = amdResult(290.0, 57.0);
        b = formula_v2::score(l);
        QVERIFY(b.total);
        QCOMPARE(*b.total, std::round(1000.0 * std::sqrt(290.0 / 1350.65 * 57.0 / 55.947)));
        qInfo() << "AMD two-part total, Linux-like:" << *b.total;
        // The total counts in the overall like any other test's.
        w.score = formula_v2::score(w).total;
        sb::TestResult cpu;
        cpu.testId = QStringLiteral("cpu");
        cpu.score = 5000.0;
        const std::optional<double> overall = sb::computeOverall({cpu, w}, [](const QString &) { return true; });
        QVERIFY(overall);
        QCOMPARE(*overall, 5000.0 + *w.score);
    }

    void onlyTheAmdNoDetectCaseGetsATwoPartTotal()
    {
        // A real detect failure (or N/A for another reason) keeps today's rule: sub-scores, no total.
        for (const sb::Status s : {sb::Status::Error, sb::Status::NotAvailable, sb::Status::Cancelled}) {
            sb::TestResult r = amdResult(404.9, 54.6, s, s == sb::Status::NotAvailable ? QStringLiteral("some other reason") : QStringLiteral("the NPU gave a wrong answer"));
            r.status = sb::Status::Partial;
            const sb::ScoreBreakdown b = formula_v2::score(r);
            QVERIFY(!b.total);
            QVERIFY(b.subScores.contains(QStringLiteral("classify")));
        }
        // The right reason, but the result doesn't say 2_of_3 (a result of another kind): no total either.
        QVERIFY(!formula_v2::score(amdResult(404.9, 54.6, sb::Status::NotAvailable, sb::npu::kAmdNoDetectReason, false)).total);
        // The LLM failed: no total, whatever else.
        sb::TestResult noLlm = amdResult(404.9, 54.6);
        noLlm.subResults[2].status = sb::Status::Error;
        noLlm.status = sb::Status::Partial;
        QVERIFY(!formula_v2::score(noLlm).total);
        QVERIFY(!formula_v2::isAmdTwoOfThree(noLlm.subResults));
        // A three-part result is scored as it always was.
        sb::TestResult three = amdResult(1350.65, 55.947, sb::Status::Ok, {}, false);
        three.metrics.append({QStringLiteral("detect.imgs"), QStringLiteral("detect"), QStringLiteral("d"), 493.71, QStringLiteral("img/s"), sb::Direction::HigherIsBetter, true});
        const sb::ScoreBreakdown b3 = formula_v2::score(three);
        QVERIFY(b3.total);
        QCOMPARE(*b3.total, 1000.0);
    }

    // ---- the NPU's power mode (Phase 4e §5)

    void theModeIsReadFromXrtSmisText()
    {
        QCOMPARE(parsePowerMode(kExamineDefault), QStringLiteral("Default"));
        QCOMPARE(parsePowerMode(examineWith(QStringLiteral("Turbo"))), QStringLiteral("Turbo"));
        QCOMPARE(parsePowerMode(QStringLiteral("Platform\n  Name : x\n")), QString());
        QCOMPARE(parsePowerMode(QString()), QString());
        QVERIFY(isKnownPowerMode(QStringLiteral("Turbo")));
        QVERIFY(isKnownPowerMode(QStringLiteral("powersaver")));
        QVERIFY(!isKnownPowerMode(QStringLiteral("turbo; calc")));
        QVERIFY(!isKnownPowerMode(QString()));
    }

    void turboIsAskedForAndTheOriginalPutBack()
    {
        FakeXrt xrt;
        {
            AmdPowerMode p(xrt.runner(), xrtPath(), marker());
            QString error;
            QVERIFY2(p.requestTurbo(&error), qPrintable(error));
            QVERIFY(p.turboOn());
            QCOMPARE(xrt.mode, QStringLiteral("Turbo"));
            // The marker was written before the mode was changed and names the original.
            QVERIFY(QFileInfo::exists(marker()));
            QFile f(marker());
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("original")).toString(), QStringLiteral("default"));
        }   // the destructor puts it back
        QCOMPARE(xrt.mode, QStringLiteral("Default"));
        QVERIFY(!QFileInfo::exists(marker()));
        // read, set, read back, then set back, read back
        QCOMPARE(xrt.calls, (QStringList{QStringLiteral("examine --report platform"), QStringLiteral("configure --pmode turbo"),
                                         QStringLiteral("examine --report platform"), QStringLiteral("configure --pmode default"),
                                         QStringLiteral("examine --report platform")}));
    }

    void anExplicitRestoreIsSafeToRepeat()
    {
        FakeXrt xrt;
        xrt.mode = QStringLiteral("Performance");
        AmdPowerMode p(xrt.runner(), xrtPath(), marker());
        QVERIFY(p.requestTurbo(nullptr));
        QVERIFY(p.restore());
        QCOMPARE(xrt.mode, QStringLiteral("Performance"));   // whatever it was, not always "default"
        const int calls = int(xrt.calls.size());
        QVERIFY(p.restore());
        QCOMPARE(int(xrt.calls.size()), calls);   // nothing more is run
    }

    void aModeThatIsAlreadyTurboIsLeftAlone()
    {
        FakeXrt xrt;
        xrt.mode = QStringLiteral("Turbo");
        {
            AmdPowerMode p(xrt.runner(), xrtPath(), marker());
            QVERIFY(p.requestTurbo(nullptr));
            QVERIFY(!QFileInfo::exists(marker()));
        }
        QCOMPARE(xrt.mode, QStringLiteral("Turbo"));
        QCOMPARE(int(xrt.calls.size()), 1);   // only the read
    }

    // Every way the tool can fail is the NPU test being N/A, and the original mode is back where it was.
    void whenTheModeCantBeSetItIsPutBackAndTheTestIsNa()
    {
        {
            FakeXrt xrt;
            xrt.refuseSet = true;
            AmdPowerMode p(xrt.runner(), xrtPath(), marker());
            QString error, detail;
            QVERIFY(!p.requestTurbo(&error, &detail));
            QCOMPARE(error, QStringLiteral("Couldn't set the AMD NPU to its top speed"));
            QVERIFY2(detail.contains(QLatin1String("permission denied")), qPrintable(detail));
            QCOMPARE(xrt.mode, QStringLiteral("Default"));
        }
        for (int kind = 0; kind < 3; ++kind) {
            FakeXrt xrt;
            xrt.noModeLine = kind == 0;
            xrt.timeOut = kind == 1;
            xrt.notStarted = kind == 2;
            AmdPowerMode p(xrt.runner(), xrtPath(), marker());
            QString error;
            QVERIFY2(!p.requestTurbo(&error), qPrintable(QString::number(kind)));
            QVERIFY(!p.turboOn());
            QVERIFY(!QFileInfo::exists(marker()));
        }
        // xrt-smi isn't there at all.
        FakeXrt xrt;
        AmdPowerMode p(xrt.runner(), m_root.filePath(QStringLiteral("nowhere/xrt-smi.exe")), marker());
        QVERIFY(!p.requestTurbo(nullptr));
        QVERIFY(xrt.calls.isEmpty());
    }

    void aModeItDoesntKnowIsNeverPutOnACommandLine()
    {
        FakeXrt xrt;
        xrt.mode = QStringLiteral("Overdrive");
        AmdPowerMode p(xrt.runner(), xrtPath(), marker());
        QVERIFY(!p.requestTurbo(nullptr));
        QCOMPARE(int(xrt.calls.size()), 1);   // read it, and that was all
        QCOMPARE(xrt.mode, QStringLiteral("Overdrive"));
    }

    // An app that died with the NPU in turbo: the next start finds the marker and puts the mode back first.
    void aLeftoverMarkerIsRestoredAtTheNextStart()
    {
        FakeXrt xrt;
        xrt.mode = QStringLiteral("Turbo");
        QVERIFY(writeFile(marker(), "{\"original\":\"default\",\"time\":\"2026-12-19T10:00:00Z\"}"));
        QCOMPARE(restoreLeftoverAmdPowerMode(xrt.runner(), xrtPath(), marker()), QString());
        QCOMPARE(xrt.mode, QStringLiteral("Default"));
        QVERIFY(!QFileInfo::exists(marker()));
        // No marker, nothing is run.
        xrt.calls.clear();
        QCOMPARE(restoreLeftoverAmdPowerMode(xrt.runner(), xrtPath(), marker()), QString());
        QVERIFY(xrt.calls.isEmpty());
    }

    void aMarkerThatCantBeRestoredStaysForTheNextTry()
    {
        FakeXrt xrt;
        xrt.mode = QStringLiteral("Turbo");
        xrt.refuseSet = true;
        QVERIFY(writeFile(marker(), "{\"original\":\"balanced\"}"));
        QVERIFY(!restoreLeftoverAmdPowerMode(xrt.runner(), xrtPath(), marker()).isEmpty());
        QVERIFY(QFileInfo::exists(marker()));
    }

    void aDamagedOrForgedMarkerIsDroppedNotObeyed()
    {
        FakeXrt xrt;
        for (const QByteArray &bad : {QByteArray("not json"), QByteArray("{\"original\":\"turbo; del x\"}"), QByteArray("{}")}) {
            QVERIFY(writeFile(marker(), bad));
            QVERIFY(!restoreLeftoverAmdPowerMode(xrt.runner(), xrtPath(), marker()).isEmpty());
            QVERIFY(!QFileInfo::exists(marker()));
        }
        QVERIFY(xrt.calls.isEmpty());   // nothing from a file like that reaches the tool
    }

    // The real tool is started with the worker's allow-listed environment and in its own folder, never in Syntheon's (nothing is run).
    void theRealToolIsStartedWithTheWorkersEnvironmentAndItsOwnFolder()
    {
        qputenv("SYNTHEON_TEST_LEAK", "1");
        qputenv("QT_PLUGIN_PATH", "/somewhere");
        const auto clean = qScopeGuard([] { qunsetenv("SYNTHEON_TEST_LEAK"); qunsetenv("QT_PLUGIN_PATH"); });
        QProcess p;
        const QString program = xrtPath();
        configureToolProcess(p, program, {QStringLiteral("examine"), QStringLiteral("--report"), QStringLiteral("platform")});
        QCOMPARE(p.program(), program);
        QCOMPARE(p.arguments(), (QStringList{QStringLiteral("examine"), QStringLiteral("--report"), QStringLiteral("platform")}));
        QCOMPARE(p.workingDirectory(), QFileInfo(program).absolutePath());
        const QProcessEnvironment env = p.processEnvironment();
        QVERIFY(!env.contains(QStringLiteral("SYNTHEON_TEST_LEAK")));
        QVERIFY(!env.contains(QStringLiteral("QT_PLUGIN_PATH")));
        QCOMPARE(env.keys(), qualcommWorkerEnvironment().keys());
        QCOMPARE(p.state(), QProcess::NotRunning);
    }

    // ---- a model with a folder in it (the Llama's cache/): kept by the loader, copied by the staging, strays removed

    void aFileOneFolderDownKeepsItsRelativeName()
    {
        QString error;
        const std::optional<Pack> pack = packFromBytes(QStringLiteral("amd-1"), embeddedManifest(*packFor(NpuVendor::Amd)), &error);
        QVERIFY2(pack, qPrintable(error));
        const PackFetcher fetcher(*pack, {}, m_root.path());
        for (const ManifestModel &m : pack->manifest.models) {
            const LoadedModel lm = loadedModelFor(fetcher, m);
            QCOMPARE(lm.files.size(), m.files.size());
            QCOMPARE(lm.files.first().name, m.workload == QLatin1String("llm") ? QStringLiteral("genai_config.json") : QStringLiteral("ResNet_int.onnx"));
            QStringList names;
            for (const PinnedFile &f : lm.files)
                names << f.name;
            QCOMPARE(names.contains(QStringLiteral("cache/txn_bins.zip")), m.workload == QLatin1String("llm"));
            // The Llama's six zero-byte files are named, not listed.
            QCOMPARE(lm.emptyFiles.size(), m.workload == QLatin1String("llm") ? 6 : 0);
            for (const QString &e : lm.emptyFiles)
                QVERIFY2(e.endsWith(QLatin1String(".super")) && !names.contains(e), qPrintable(e));
        }
    }

    void stagingCopiesAFileOneFolderDownAndRemovesWhatIsntListed()
    {
        QTemporaryDir src;
        LoadedModel m;
        m.name = QStringLiteral("llm");
        m.dir = src.path();
        const auto add = [&](const QString &name, const QByteArray &data) {
            QVERIFY(writeFile(m.dir + QLatin1Char('/') + name, data));
            m.files.append({name, data.size(), QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex())});
        };
        add(QStringLiteral("genai_config.json"), "{}");
        add(QStringLiteral("cache/txn_bins.zip"), "zip");
        add(QStringLiteral("model.bin"), "bin");
        m.path = m.dir + QStringLiteral("/genai_config.json");

        const StagedModel st = stageAmdModel(nullptr, m_root.path(), m);
        QVERIFY2(st.ok, qPrintable(st.error));
        QVERIFY(QFileInfo(st.model.dir + QStringLiteral("/cache/txn_bins.zip")).isFile());
        QCOMPARE(st.model.path, st.model.dir + QStringLiteral("/genai_config.json"));

        // Strays: a file, a part file, a folder nobody listed (with something in it), a stray in the listed folder.
        QVERIFY(writeFile(st.model.dir + QStringLiteral("/stray.txt"), "x"));
        QVERIFY(writeFile(st.model.dir + QStringLiteral("/model.bin.part"), "x"));
        QVERIFY(writeFile(st.model.dir + QStringLiteral("/other/plugin.dll"), "x"));
        QVERIFY(writeFile(st.model.dir + QStringLiteral("/cache/extra.bin"), "x"));
        const StagedModel again = stageAmdModel(nullptr, m_root.path(), m);
        QVERIFY2(again.ok, qPrintable(again.error));
        QVERIFY(!QFileInfo::exists(st.model.dir + QStringLiteral("/stray.txt")));
        QVERIFY(!QFileInfo::exists(st.model.dir + QStringLiteral("/model.bin.part")));
        QVERIFY(!QFileInfo::exists(st.model.dir + QStringLiteral("/other")));
        QVERIFY(!QFileInfo::exists(st.model.dir + QStringLiteral("/cache/extra.bin")));
        QVERIFY(QFileInfo::exists(st.model.dir + QStringLiteral("/cache/txn_bins.zip")));
        QVERIFY(QFileInfo::exists(st.model.dir + QStringLiteral("/model.bin")));

        // The zero-byte files a model needs are made empty in the copy, and survive a second staging and its clean-up.
        LoadedModel withEmpty = m;
        withEmpty.emptyFiles = {QStringLiteral("a.super"), QStringLiteral("cache/b.super")};
        const StagedModel e1 = stageAmdModel(nullptr, m_root.path(), withEmpty);
        QVERIFY2(e1.ok, qPrintable(e1.error));
        QVERIFY(e1.model.dir != st.model.dir);   // a model with other empty files is another copy
        for (const QString &n : withEmpty.emptyFiles) {
            const QFileInfo fi(e1.model.dir + QLatin1Char('/') + n);
            QVERIFY2(fi.isFile() && fi.size() == 0, qPrintable(n));
        }
        QVERIFY(writeFile(e1.model.dir + QStringLiteral("/a.super"), "something put there"));   // not empty any more: made empty again
        const StagedModel e2 = stageAmdModel(nullptr, m_root.path(), withEmpty);
        QVERIFY2(e2.ok, qPrintable(e2.error));
        QCOMPARE(QFileInfo(e2.model.dir + QStringLiteral("/a.super")).size(), qint64(0));
        QVERIFY(QFileInfo(e2.model.dir + QStringLiteral("/cache/b.super")).isFile());
        // An empty file named like a listed one, or one with a bad name, is refused.
        LoadedModel bad = m;
        bad.emptyFiles = {QStringLiteral("model.bin")};
        QVERIFY(!stageAmdModel(nullptr, m_root.path(), bad).ok);
        bad.emptyFiles = {QStringLiteral("../x.super")};
        QVERIFY(!stageAmdModel(nullptr, m_root.path(), bad).ok);

        // Two folders down, or a name that breaks the strict rule, is refused.
        LoadedModel deep = m;
        deep.files[1].name = QStringLiteral("a/b/c.zip");
        QVERIFY(!stageAmdModel(nullptr, m_root.path(), deep).ok);
        deep = m;
        deep.files[1].name = QStringLiteral("cache/../x.zip");
        QVERIFY(!stageAmdModel(nullptr, m_root.path(), deep).ok);
    }

    void theManifestMayNameEmptyFilesButOnlyPlainOnes()
    {
        const auto manifest = [](const QString &empties) {
            return QByteArray("{\"schema\":1,\"pack_version\":\"a1\",\"models\":[{\"id\":\"m\",\"vendor\":\"amd\",\"workload\":\"llm\",\"precision\":\"INT4\",\"empty_files\":")
                + empties.toUtf8() + ",\"files\":[{\"path\":\"amd/llm/m/1/x.json\",\"size\":3,\"sha256\":\"" + QByteArray(64, 'a') + "\"}]}]}";
        };
        QString error;
        std::optional<Pack> ok = packFromBytes(QStringLiteral("t"), manifest(QStringLiteral("[\"a.super\",\"cache/b.super\"]")), &error);
        QVERIFY2(ok, qPrintable(error));
        QCOMPARE(ok->manifest.models.first().emptyFiles, (QStringList{QStringLiteral("a.super"), QStringLiteral("cache/b.super")}));
        for (const char *bad : {"[\"../a\"]", "[\"a/b/c\"]", "[\"/abs\"]", "[\"a\",\"a\"]", "[\"a__b\"]", "[\"\"]"})
            QVERIFY2(!packFromBytes(QStringLiteral("t"), manifest(QString::fromLatin1(bad)), &error), bad);
    }


    void theMemlockFloors()
    {
        QVERIFY(w::checkMemlock(~std::uint64_t(0), true).empty());
        QVERIFY(w::checkMemlock(w::kMemlockLlmBytes, true).empty());
        QVERIFY(!w::checkMemlock(w::kMemlockLlmBytes - 1, true).empty());
        QVERIFY(!w::checkMemlock(640ull << 20, true).empty());           // the LLM hangs here without a word
        QVERIFY(w::checkMemlock(64ull << 20, false).empty());            // the classifier is fine at 64 MB
        QVERIFY(!w::checkMemlock(32ull << 20, false).empty());
        QVERIFY(w::checkMemlock(8ull << 20, true).find("8 MB") != std::string::npos);
    }

#if defined(Q_OS_LINUX)
    // The libncurses link for a PC that only has the wide build (Arch and relatives).
    void aWideOnlyNcursesGetsALinkInSyntheonsOwnFolder()
    {
        QVERIFY(writeFile(m_root.filePath(QStringLiteral("usr/lib/libncursesw.so.6.6")), "wide"));
        QVERIFY(QFile::link(QStringLiteral("libncursesw.so.6.6"), m_root.filePath(QStringLiteral("usr/lib/libncursesw.so.6"))));
        const QString folder = amdNcursesCompatFolder(m_root.path());
        QVERIFY(!folder.isEmpty());
        QCOMPARE(QFileInfo(folder + QStringLiteral("/libncurses.so.6")).canonicalFilePath(), QFileInfo(m_root.filePath(QStringLiteral("usr/lib/libncursesw.so.6.6"))).canonicalFilePath());
        QVERIFY(!folder.startsWith(m_root.filePath(QStringLiteral("usr"))));   // not in the system's folders
        QCOMPARE(amdNcursesCompatFolder(m_root.path()), folder);              // again: the same link, nothing new
        // The plain library, when it is there, means no link is made.
        QVERIFY(writeFile(m_root.filePath(QStringLiteral("usr/lib/libncurses.so.6")), "plain"));
        QCOMPARE(amdNcursesCompatFolder(m_root.path()), QString());
    }

    void noNcursesAtAllMakesNoLink()
    {
        QCOMPARE(amdNcursesCompatFolder(m_root.path()), QString());
    }

    // The .deb reader, on a deb built here: ar with a data tar.gz (no AMD file involved).
    void aDebIsListedAndOnlyTheNamedMembersAreUnpacked()
    {
        const DebTools tools = findDebTools();
        if (tools.tar.isEmpty() || tools.gzip.isEmpty())
            QSKIP("no tar or gzip");
        const QString src = m_root.filePath(QStringLiteral("src"));
        QVERIFY(writeFile(src + QStringLiteral("/opt/x/lib/liba.so.1"), "AAAA"));
        QVERIFY(writeFile(src + QStringLiteral("/opt/x/lib/libb.so.1"), "BBBBBB"));
        QVERIFY(writeFile(src + QStringLiteral("/opt/x/share/doc.txt"), "doc"));
        QVERIFY(QFile::link(QStringLiteral("liba.so.1"), src + QStringLiteral("/opt/x/lib/liba.so")));
        const QString dataTar = m_root.filePath(QStringLiteral("data.tar.gz"));
        QProcess tar;
        tar.start(tools.tar, {QStringLiteral("-czf"), dataTar, QStringLiteral("-C"), src, QStringLiteral("./opt")});
        QVERIFY(tar.waitForFinished(10000) && tar.exitCode() == 0);
        const auto member = [](const QByteArray &name, const QByteArray &data) {
            QByteArray h = name + '/';
            h = h.leftJustified(16, ' ') + QByteArray("0").leftJustified(12, ' ') + QByteArray("0").leftJustified(6, ' ') + QByteArray("0").leftJustified(6, ' ')
                + QByteArray("100644").leftJustified(8, ' ') + QByteArray::number(data.size()).leftJustified(10, ' ') + "`\n";
            return h + data + (data.size() % 2 ? QByteArray("\n") : QByteArray());
        };
        QFile gz(dataTar);
        QVERIFY(gz.open(QIODevice::ReadOnly));
        const QString deb = m_root.filePath(QStringLiteral("test.deb"));
        QVERIFY(writeFile(deb, "!<arch>\n" + member("debian-binary", "2.0\n") + member("control.tar.gz", "ctl") + member("data.tar.gz", gz.readAll())));

        QString name, error;
        qint64 offset = 0, size = 0;
        QVERIFY2(debDataMember(deb, &name, &offset, &size, &error), qPrintable(error));
        QCOMPARE(name, QStringLiteral("data.tar.gz"));
        QCOMPARE(size, QFileInfo(dataTar).size());
        QVERIFY(!debDataMember(dataTar, &name, &offset, &size, &error));   // not a deb

        auto archiver = makeDebArchiver(nullptr, tools);
        QStringList names;
        QVERIFY2(archiver->list(deb, QStringLiteral("deb"), &names, &error, {}), qPrintable(error));
        QVERIFY(names.contains(QStringLiteral("opt/x/lib/liba.so.1")));
        QVERIFY(names.contains(QStringLiteral("opt/x/share/doc.txt")));
        QVERIFY(!names.contains(QStringLiteral("./opt/x/lib/liba.so.1")));   // names come without the leading ./
        const QString into = m_root.filePath(QStringLiteral("out"));
        QVERIFY(QDir().mkpath(into));
        QVERIFY2(archiver->extract(deb, QStringLiteral("deb"), into, {QStringLiteral("opt/x/lib/liba.so.1"), QStringLiteral("opt/x/lib/libb.so.1")}, &error, {}), qPrintable(error));
        QVERIFY(QFileInfo(into + QStringLiteral("/opt/x/lib/liba.so.1")).isFile());
        QVERIFY(QFileInfo(into + QStringLiteral("/opt/x/lib/libb.so.1")).isFile());
        QVERIFY(!QFileInfo::exists(into + QStringLiteral("/opt/x/share/doc.txt")));   // only what was named
        QVERIFY(!QFileInfo(into + QStringLiteral("/opt/x/lib/liba.so")).isSymLink());
        // a cut-short deb fails with a message, not a half unpack
        QFile cut(deb);
        QVERIFY(cut.open(QIODevice::ReadWrite));
        cut.resize(cut.size() - 20);
        cut.close();
        QVERIFY(!archiver->list(deb, QStringLiteral("deb"), &names, &error, {}));
        QVERIFY(!error.isEmpty());
    }

    // The real downloads, only when pointed at them (SYNTHEON_TEST_AMD_LINUX_DOWNLOADS=<folder with the .deb and the XRT zip>): the
    // pin's members are listed and unpacked, and every file is the pinned size and SHA-256. Nothing is installed anywhere.
    void theRealDownloadsUnpackToThePinnedFiles()
    {
        const QString dir = qEnvironmentVariable("SYNTHEON_TEST_AMD_LINUX_DOWNLOADS");
        if (dir.isEmpty())
            QSKIP("SYNTHEON_TEST_AMD_LINUX_DOWNLOADS isn't set");
        const RuntimePin *pin = runtimePinFor(NpuVendor::Amd, QStringLiteral("linux"), QStringLiteral("x86_64"));
        QVERIFY(pin);
        auto archiver = makeSystemArchiver();
        QVERIFY(archiver);
        for (int i = 0; i < pin->archives.size(); ++i) {
            const QString file = dir + QLatin1Char('/') + pin->archives.at(i).name;
            QVERIFY2(QFileInfo(file).size() == pin->archives.at(i).size, qPrintable(file));
            QStringList members, names;
            for (const RuntimeFile &f : pin->files)
                if (f.archive == i)
                    members << f.archivePath;
            QString error;
            QVERIFY2(archiver->list(file, pin->archives.at(i).format, &names, &error, {}), qPrintable(error));
            for (const QString &m : members)
                QVERIFY2(names.contains(m), qPrintable(m));
            const QString into = m_root.filePath(QStringLiteral("real%1").arg(i));
            QVERIFY(QDir().mkpath(into));
            QVERIFY2(archiver->extract(file, pin->archives.at(i).format, into, members, &error, {}), qPrintable(error));
            for (const RuntimeFile &f : pin->files) {
                if (f.archive != i)
                    continue;
                QFile out(into + QLatin1Char('/') + f.archivePath);
                QVERIFY2(out.open(QIODevice::ReadOnly), qPrintable(f.archivePath));
                QCOMPARE(out.size(), f.size);
                QCryptographicHash h(QCryptographicHash::Sha256);
                h.addData(&out);
                QCOMPARE(QString::fromLatin1(h.result().toHex()), f.sha256);
            }
        }
    }
#endif

    // Linux: the worker's environment names the engine's folder, XRT's lib, the ncurses folder and XILINX_XRT (the pinned xrt folder).
    void theLinuxWorkerEnvironmentHasXilinxXrtAndTheLibraryPath()
    {
        QProcessEnvironment base;
        base.insert(QStringLiteral("HOME"), QStringLiteral("/h"));
        const QProcessEnvironment e = amdLinuxWorkerEnvironment(QStringLiteral("/r/amd/ryzenai-1.9.0/ryzenai"), QStringLiteral("/r/.compat/amd"), base);
        QCOMPARE(e.value(QStringLiteral("XILINX_XRT")), QStringLiteral("/r/amd/ryzenai-1.9.0/xrt"));
        QCOMPARE(e.value(QStringLiteral("LD_LIBRARY_PATH")),
                 QStringLiteral("/r/amd/ryzenai-1.9.0/ryzenai:/r/amd/ryzenai-1.9.0/xrt/lib:/r/.compat/amd"));
        QCOMPARE(e.value(QStringLiteral("HOME")), QStringLiteral("/h"));
        QCOMPARE(amdLinuxWorkerEnvironment(QStringLiteral("/r/ryzenai"), QString(), base).value(QStringLiteral("LD_LIBRARY_PATH")), QStringLiteral("/r/ryzenai:/r/xrt/lib"));
    }

    // ---- the engine, against a fake worker

    void theEngineRunsClassifyAndTheLlmAndRestoresTheModeAtTheEnd()
    {
        QTemporaryDir models;
        const auto model = [&](const QString &id, const QString &first, const QByteArray &content) {
            LoadedModel m;
            m.name = id;
            m.dir = models.filePath(id);
            m.path = m.dir + QLatin1Char('/') + first;
            writeFile(m.path, content);
            writeFile(m.dir + QStringLiteral("/check.json"), "{}");
            m.files = {{first, content.size(), QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex())},
                       {QStringLiteral("check.json"), 2, QString::fromLatin1(QCryptographicHash::hash("{}", QCryptographicHash::Sha256).toHex())}};
            return m;
        };
        EngineContext ctx;
        ctx.deviceName = QStringLiteral("AMD NPU");
        ctx.driverVersion = QStringLiteral("32.0.20102.4480");
        ctx.pciId = QStringLiteral("1022:17f0");
        ctx.models[QStringLiteral("classify")] = model(QStringLiteral("classify"), QStringLiteral("ResNet_int.onnx"), "resnet");
        ctx.models[QStringLiteral("llm")] = model(QStringLiteral("llm"), QStringLiteral("genai_config.json"), "llama");
        // The manifest's zero-byte files: created in the copy the worker is given, and named to the worker, which checks them before it opens the
        // folder. The same on Windows and Linux (Linux has no administrator-only tree, but the copy is made all the same).
        ctx.models[QStringLiteral("llm")].emptyFiles = {QStringLiteral("a.super"), QStringLiteral("cache/b.super")};

        FakeXrt xrt;
        QString log = m_root.filePath(QStringLiteral("commands.log")), paths = m_root.filePath(QStringLiteral("paths.log"));
        QualcommEngineConfig c;
        c.amd = true;
        c.workerPath = QStringLiteral(SB_FAKE_NPUWORKER);
        c.workerArguments = {QStringLiteral("ok")};
        c.runtimeDir = QStringLiteral("/runtime/ryzenai");
        c.runtimeVersion = QStringLiteral("1.9.0");
        c.root = m_root.path();
        c.runtimeDigest = QStringLiteral("runtime-digest");
        c.commandRunner = xrt.runner();
        c.xrtSmiPath = xrtPath();
        c.powerMarkerPath = marker();
        c.environment = QProcessEnvironment::systemEnvironment();
        c.environment.insert(QStringLiteral("FAKE_NPU_LOG"), log);
        c.environment.insert(QStringLiteral("FAKE_NPU_PATHS"), paths);
        c.stopGraceMs = 400;
        c.initTimeoutMs = 20000;
        c.windowSlackMs = 20000;
        {
            auto engine = makeQualcommEngine(c);
            engine->setContext(ctx);
            QString error;
            QVERIFY2(engine->init({}, &error), qPrintable(error));
            QCOMPARE(engine->backendName(), QStringLiteral("amd-npu"));
            QCOMPARE(engine->runtimeVersion(), QStringLiteral("Ryzen AI 1.9.0 · ONNX Runtime 1.30.0"));
            QCOMPARE(engine->llmRateBasis(), QStringLiteral("decode"));
            QCOMPARE(engine->perfRequest(), QStringLiteral("amd:pmode-turbo"));
            QCOMPARE(xrt.mode, QStringLiteral("Turbo"));   // before the first window
            Inference r;
            QVERIFY2(engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error), qPrintable(error));
            QCOMPARE(r.units, std::int64_t(2500));
            QVERIFY2(engine->runWindow(QStringLiteral("llm"), ctx.models.at(QStringLiteral("llm")), r, &error), qPrintable(error));
            QCOMPARE(r.units, std::int64_t(380));
            // Detect isn't something this engine has a model for.
            QVERIFY(!engine->runWindow(QStringLiteral("detect"), {}, r, &error));
            QVERIFY(QFileInfo::exists(marker()));
        }   // the engine ends: the mode is put back and the marker goes
        QCOMPARE(xrt.mode, QStringLiteral("Default"));
        QVERIFY(!QFileInfo::exists(marker()));
        QFile f(paths);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString seen = QString::fromUtf8(f.readAll());
        // The worker only ever gets the copies in the administrator-only tree, and the LLM as a folder.
        // (the worker writes the paths as Windows shows them, so the folders are compared that way)
        QVERIFY2(seen.contains(QDir::toNativeSeparators(amdStageRoot(m_root.path()))), qPrintable(seen));
        QVERIFY2(!seen.contains(QDir::toNativeSeparators(models.path())), qPrintable(seen));
        QVERIFY2(seen.contains(QStringLiteral("llm_required=a.super|cache/b.super")), qPrintable(seen));
        const LoadedModel &llm = ctx.models.at(QStringLiteral("llm"));
        for (const QString &n : llm.emptyFiles) {
            const QFileInfo fi(stagingDir(QStringLiteral("amd"), llm, m_root.path()) + QLatin1Char('/') + n);
            QVERIFY2(fi.isFile() && fi.size() == 0, qPrintable(fi.filePath()));
        }
    }

    void whenTheModeCantBeSetTheEngineIsNaAndTheWorkerNeverRunsAWindow()
    {
        QTemporaryDir models;
        LoadedModel cm, lm;
        for (LoadedModel *m : {&cm, &lm}) {
            const bool isLlm = m == &lm;
            m->name = isLlm ? QStringLiteral("llm") : QStringLiteral("classify");
            m->dir = models.filePath(m->name);
            m->path = m->dir + QStringLiteral("/m.bin");
            writeFile(m->path, "x");
            m->files = {{QStringLiteral("m.bin"), 1, QString::fromLatin1(QCryptographicHash::hash("x", QCryptographicHash::Sha256).toHex())}};
        }
        EngineContext ctx;
        ctx.models[QStringLiteral("classify")] = cm;
        ctx.models[QStringLiteral("llm")] = lm;
        FakeXrt xrt;
        xrt.refuseSet = true;
        QString log = m_root.filePath(QStringLiteral("commands.log"));
        QualcommEngineConfig c;
        c.amd = true;
        c.workerPath = QStringLiteral(SB_FAKE_NPUWORKER);
        c.workerArguments = {QStringLiteral("ok")};
        c.runtimeDir = QStringLiteral("/runtime/ryzenai");
        c.runtimeVersion = QStringLiteral("1.9.0");
        c.root = m_root.path();
        c.runtimeDigest = QStringLiteral("runtime-digest");
        c.commandRunner = xrt.runner();
        c.xrtSmiPath = xrtPath();
        c.powerMarkerPath = marker();
        c.environment = QProcessEnvironment::systemEnvironment();
        c.environment.insert(QStringLiteral("FAKE_NPU_LOG"), log);
        c.stopGraceMs = 400;
        auto engine = makeQualcommEngine(c);
        engine->setContext(ctx);
        QString error;
        QVERIFY(!engine->init({}, &error));
        QCOMPARE(engine->notAvailableReason(), QStringLiteral("Couldn't set the AMD NPU to its top speed"));
        QVERIFY(!QFileInfo::exists(marker()));
        QCOMPARE(xrt.mode, QStringLiteral("Default"));
        QFile f(log);
        if (f.open(QIODevice::ReadOnly))
            QVERIFY(!QString::fromUtf8(f.readAll()).contains(QStringLiteral("window")));
    }

    void onLinuxThePowerModeIsNotAskedForAndTheResultSaysSo()
    {
        QTemporaryDir models;
        LoadedModel cm, lm;
        for (LoadedModel *m : {&cm, &lm}) {
            const bool isLlm = m == &lm;
            m->name = isLlm ? QStringLiteral("llm") : QStringLiteral("classify");
            m->dir = models.filePath(m->name);
            m->path = m->dir + QStringLiteral("/m.bin");
            writeFile(m->path, "x");
            m->files = {{QStringLiteral("m.bin"), 1, QString::fromLatin1(QCryptographicHash::hash("x", QCryptographicHash::Sha256).toHex())}};
        }
        EngineContext ctx;
        ctx.models[QStringLiteral("classify")] = cm;
        ctx.models[QStringLiteral("llm")] = lm;
        FakeXrt xrt;
        xrt.refuseSet = true;
        QString log = m_root.filePath(QStringLiteral("commands.log"));
        QualcommEngineConfig c;
        c.amd = true;
        c.workerPath = QStringLiteral(SB_FAKE_NPUWORKER);
        c.workerArguments = {QStringLiteral("ok")};
        c.runtimeDir = QStringLiteral("/runtime/ryzenai");
        c.runtimeVersion = QStringLiteral("1.9.0");
        c.root = m_root.path();
        c.runtimeDigest = QStringLiteral("runtime-digest");
        c.commandRunner = xrt.runner();
        c.requestPowerMode = false;
        c.xrtSmiPath = xrtPath();
        c.powerMarkerPath = marker();
        c.environment = QProcessEnvironment::systemEnvironment();
        c.environment.insert(QStringLiteral("FAKE_NPU_LOG"), log);
        c.stopGraceMs = 400;
        auto engine = makeQualcommEngine(c);
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        QCOMPARE(engine->perfRequest(), QStringLiteral("amd:pmode-default"));   // not requested: xrt-smi needs root there and turbo moves the rates by about 1%
        QVERIFY(xrt.calls.isEmpty());                                            // the tool isn't run at all
        QVERIFY(!QFileInfo::exists(marker()));
    }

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
