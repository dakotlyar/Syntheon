// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/models/plain_names.h"

#include <QTest>

using namespace sb;

class TestPlainNames : public QObject
{
    Q_OBJECT

private slots:
    void storagePatternsGetPlainNamesAndKeepTheTechnicalOne()
    {
        const PlainName p = plainMeasurementName("Seq 1M Q8T1");
        QCOMPARE(p.plain, QString("Sequential, 8 at once"));
        QCOMPARE(p.technical, QString("Seq 1M Q8T1"));
        QCOMPARE(plainMeasurementName("Random 4K Q1T1").plain, QString("Random, one at a time"));
        QCOMPARE(plainMeasurementName("Latency (4K Q1T1)").plain, QString("Response time"));
        QCOMPARE(plainMeasurementName("p99.9 latency").plain, QString("Slowest responses (1 in 1000)"));
    }

    void aPatternWithAFieldKeepsTheField()
    {
        const PlainName p = plainMeasurementName("Seq 1M Q8T1 read");
        QCOMPARE(p.plain, QString("Sequential, 8 at once · read speed"));
        QCOMPARE(p.technical, QString("Seq 1M Q8T1 read"));
        QCOMPARE(plainMeasurementName("Random 4K Q32T1 write IOPS").plain, QString("Random, 32 at once · writes per second"));
    }

    void aMetricIsNeverShownUnderItsKey()
    {
        QCOMPARE(metricDisplayName("Integer", "int.rate"), QString("Integer"));
        QCOMPARE(metricDisplayName("int.rate", "int.rate"), QString("Int rate"));
        QCOMPARE(metricDisplayName("", "seq1m_q8t1.read"), QString("Seq1m q8t1 read"));
        QCOMPARE(metricDisplayName("  ", "x"), QString("X"));
        QCOMPARE(metricDisplayName("", ""), QString(""));
    }

    void unknownNamesPassThroughWithNoTechnicalPart()
    {
        for (const QString &name : {QString("Memory latency"), QString("Sequential read"), QString(), QString("Seq 1M Q8T1 sideways")}) {
            const PlainName p = plainMeasurementName(name);
            QCOMPARE(p.plain, name.trimmed());
            QVERIFY(p.technical.isEmpty());
        }
    }
};

QTEST_APPLESS_MAIN(TestPlainNames)
#include "tst_plain_names.moc"
