// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/itest.h"
#include "core/redact.h"
#include "core/result_rules.h"
#include "core/result_json.h"

#include <QDir>
#include <QJsonArray>
#include <QTest>

#include <cmath>

using namespace sb;

namespace {

ResultJson sample()
{
    ResultJson in;
    in.run.uuid = QUuid::createUuid();
    in.run.status = RunStatus::Completed;
    in.run.startedAt = QDateTime::currentDateTimeUtc();
    in.run.finishedAt = in.run.startedAt.addSecs(10);
    in.run.appVersion = QStringLiteral("0.8.0");
    in.run.appBuild = QStringLiteral("linux-x64 abc1234");
    in.run.system.machineLabel = QStringLiteral("Example PC");
    in.run.system.data = QJsonObject{
        {QStringLiteral("machine"), QJsonObject{{QStringLiteral("hostname"), QStringLiteral("bench-01")},
                                                 {QStringLiteral("serial_number"), QStringLiteral("SN123")},
                                                 {QStringLiteral("system_uuid"), QStringLiteral("u")},
                                                 {QStringLiteral("model"), QStringLiteral("Desktop")}}},
        {QStringLiteral("nics"), QJsonArray{QJsonObject{{QStringLiteral("mac_address"), QStringLiteral("aa:bb")}, {QStringLiteral("name"), QStringLiteral("eth0")}}}},
        {QStringLiteral("serialNumber"), QStringLiteral("SN9")}};

    TestResult cpu;
    cpu.testId = QStringLiteral("cpu");
    cpu.status = Status::Ok;
    cpu.score = 1000.0;
    cpu.metrics.append({QStringLiteral("latency.p99"), {}, QStringLiteral("p99"), 3.5, QStringLiteral("ms"), Direction::LowerIsBetter, true});
    cpu.metrics.append({QStringLiteral("bad"), {}, QStringLiteral("nan"), std::nan(""), QStringLiteral("x"), Direction::Neutral, false});
    cpu.subResults.append({QStringLiteral("int"), Status::Ok, {}, 1100.0});
    cpu.options.insert(QStringLiteral("drive"), QDir::homePath() + QStringLiteral("/scratch"));

    TestResult npu = TestResult::notAvailable(QStringLiteral("runtime missing in %1/data/Syntheon (see https://user:pw@example.org/p?token=abc)").arg(QDir::homePath()));
    npu.testId = QStringLiteral("npu");
    in.tests = {cpu, npu};
    return in;
}

} // namespace

class TestResultJson : public QObject
{
    Q_OBJECT
private slots:
    void aTestWithNoScoreHasNullNeverZero()
    {
        const QJsonObject o = resultToJson(sample());
        const QJsonObject npu = o.value(QStringLiteral("tests")).toArray().at(1).toObject();
        QCOMPARE(npu.value(QStringLiteral("status")).toString(), QStringLiteral("not_available"));
        QVERIFY(npu.value(QStringLiteral("score")).isNull());
        QCOMPARE(npu.value(QStringLiteral("scoreComplete")).toBool(), false);
        const QJsonObject cpu = o.value(QStringLiteral("tests")).toArray().at(0).toObject();
        QCOMPARE(cpu.value(QStringLiteral("score")).toDouble(), 1000.0);
        QCOMPARE(cpu.value(QStringLiteral("subtests")).toObject().value(QStringLiteral("int")).toObject().value(QStringLiteral("score")).toDouble(), 1100.0);
    }

    void everyStringIsRedactedOfHomeFolderAndUrlSecrets()
    {
        const QByteArray bytes = resultToJsonBytes(sample());
        const QString home = QDir::homePath();
        QVERIFY2(home.size() > 3, "the test home must be a real folder");
        QVERIFY2(!bytes.contains(home.toUtf8()), "the home folder leaked");
        QVERIFY(!bytes.contains("user:pw"));
        QVERIFY(!bytes.contains("token=abc"));
#ifdef Q_OS_WIN
        const QByteArray homeToken("%USERPROFILE%");
#else
        const QByteArray homeToken("~");
#endif
        QVERIFY(bytes.contains(homeToken + "/data/Syntheon"));
        QVERIFY(bytes.contains(homeToken + "/scratch"));  // an option value too
        // Other users' mounts and profiles, whoever is running (made-up names).
        QCOMPARE(redactPaths(QStringLiteral("/run/media/zed/USB/a and /media/zed/b and C:\\Users\\Zed\\x"), QStringLiteral("/home/ann")),
                 QStringLiteral("/run/media/<user>/USB/a and /media/<user>/b and C:\\Users\\<user>\\x"));
        // A folder that only starts with the home folder's name is not the home folder.
#ifdef Q_OS_WIN
        QCOMPARE(redactPaths(QStringLiteral("X:\\Example\\ANN\\x and X:/Example/Annabel/y"), QStringLiteral("X:/Example/Ann")),
                 QStringLiteral("%USERPROFILE%\\x and X:/Example/Annabel/y"));
#else
        QCOMPARE(redactPaths(QStringLiteral("/example/ann/x and /example/annabel/y"), QStringLiteral("/example/ann")),
                 QStringLiteral("~/x and /example/annabel/y"));
#endif
    }

    void serialsUuidsAndMacsNeverAppearButHostnameAndRunIdStay()
    {
        const ResultJson in = sample();
        const QByteArray bytes = resultToJsonBytes(in);
        QVERIFY(!bytes.contains("SN123"));
        QVERIFY(!bytes.contains("SN9"));
        QVERIFY(!bytes.contains("aa:bb"));
        QVERIFY(!bytes.contains("system_uuid"));
        QVERIFY(bytes.contains("bench-01"));
        QVERIFY(bytes.contains("machineLabel"));
        QVERIFY(bytes.contains(in.run.uuid.toString(QUuid::WithoutBraces).toUtf8()));
        QVERIFY(isSensitiveSystemKey(QStringLiteral("Serial")));
        QVERIFY(isSensitiveSystemKey(QStringLiteral("mac")));
        QVERIFY(!isSensitiveSystemKey(QStringLiteral("machine")));
        QVERIFY(!isSensitiveSystemKey(QStringLiteral("machineLabel")));
        QVERIFY(!isSensitiveSystemKey(QStringLiteral("macros")));
    }

    void metricsKeepTheirDottedKeysAndNumbersStayFinite()
    {
        const QJsonObject cpu = resultToJson(sample()).value(QStringLiteral("tests")).toArray().at(0).toObject();
        const QJsonArray metrics = cpu.value(QStringLiteral("metrics")).toArray();
        QCOMPARE(metrics.at(0).toObject().value(QStringLiteral("key")).toString(), QStringLiteral("latency.p99"));
        QCOMPARE(metrics.at(0).toObject().value(QStringLiteral("direction")).toString(), QStringLiteral("lower"));
        QVERIFY(metrics.at(1).toObject().value(QStringLiteral("value")).isNull());  // NaN is null, not an invalid file
    }

    void aPartialStorageResultCarriesTheNoteInTheFile()
    {
        ResultJson in = sample();
        in.tests[0].testId = QStringLiteral("storage");
        QVERIFY(resultToJson(in).value(QStringLiteral("tests")).toArray().at(0).toObject().value(QStringLiteral("note")).isNull());
        in.tests[0].options.insert(QString(kSubTestsOptionKey), QStringList{QStringLiteral("rnd4k_q1t1")});
        const QJsonObject t = resultToJson(in).value(QStringLiteral("tests")).toArray().at(0).toObject();
        QVERIFY(t.value(QStringLiteral("note")).toString().contains(QStringLiteral("not after the full Storage test's writes")));
        QVERIFY(t.value(QStringLiteral("score")).toDouble() == 1000.0);  // the score is untouched
    }

    void rawOnlyWithTheSwitch()
    {
        ResultJson in = sample();
        in.raw[QStringLiteral("cpu")] = {{QStringLiteral("int.rate"), QStringLiteral("MOps/s"), {1.0, 2.0, 3.0}}};
        QVERIFY(!resultToJson(in).value(QStringLiteral("tests")).toArray().at(0).toObject().contains(QStringLiteral("raw")));
        in.includeRaw = true;
        const QJsonArray raw = resultToJson(in).value(QStringLiteral("tests")).toArray().at(0).toObject().value(QStringLiteral("raw")).toArray();
        QCOMPARE(raw.size(), 1);
        QCOMPARE(raw.at(0).toObject().value(QStringLiteral("windows")).toArray().size(), 3);
    }
};

QTEST_MAIN(TestResultJson)
#include "tst_result_json.moc"
