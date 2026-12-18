// SPDX-License-Identifier: GPL-3.0-or-later
#include "sysinfo/hardware_text.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QTest>

using namespace sb;

namespace {

QJsonObject module(double gib, const QString &type)
{
    return QJsonObject{{"size_bytes", gib * 1024 * 1024 * 1024}, {"type", type}};
}

QJsonObject volume(const QString &mount, double bytes, const QString &bus, const QString &kind, const QString &model = "Made-up drive")
{
    return QJsonObject{{"mount", mount}, {"total_bytes", bytes}, {"bus", bus}, {"kind", kind}, {"model", model}};
}

// A made-up Windows PC: two drives, two GPUs, 2 x 16 GiB LPDDR5X.
QJsonObject pc()
{
    QJsonObject d;
    d["cpu"] = QJsonObject{{"name", "Intel(R) Core(TM) Ultra 7 268V"}, {"cores", 8}, {"threads", 8}, {"base_mhz", 2200}};
    d["memory"] = QJsonObject{{"total_bytes", 31.5 * 1024 * 1024 * 1024},
                              {"modules_known", true},
                              {"modules", QJsonArray{module(16, "LPDDR5X"), module(16, "LPDDR5X")}}};
    d["gpus"] = QJsonArray{QJsonObject{{"name", "Intel(R) Arc(TM) 140V GPU"}}, QJsonObject{{"name", "Made-up Discrete 9000"}}};
    d["storage"] = QJsonArray{volume("C:", 1'000'204'886'016.0, "NVMe", "SSD"), volume("D:", 512'110'190'592.0, "SATA", "SSD"),
                              volume("E:", 4'000'787'030'016.0, "SATA", "HDD")};
    d["npus"] = QJsonArray{QJsonObject{{"name", "Intel(R) AI Boost"}}};
    d["os"] = QJsonObject{{"name", "Windows 11"}};
    return d;
}

} // namespace

class TestHardwareText : public QObject
{
    Q_OBJECT

private slots:
    void cpuHasNoClock()
    {
        QCOMPARE(hardwareText("cpu", pc()), QString("8 cores, 8 threads"));
        QJsonObject d = pc();
        d["cpu"] = QJsonObject{{"cores", 1}, {"threads", 1}, {"max_mhz", 5000}};
        QCOMPARE(hardwareText("cpu", d), QString("1 core, 1 thread"));
        d["cpu"] = QJsonObject{{"cores", 6}};
        QCOMPARE(hardwareText("cpu", d), QString("6 cores"));
        d["cpu"] = QJsonObject{};
        QCOMPARE(hardwareText("cpu", d), QString());
    }

    void ramSumsModulesAndKnowsTheType()
    {
        QCOMPARE(hardwareText("ram", pc()), QString("32 GB LPDDR5X"));
        QJsonObject d = pc();
        QJsonObject mem = d["memory"].toObject();
        mem["modules"] = QJsonArray{module(16, "DDR5"), module(8, "DDR4")};
        d["memory"] = mem;
        QCOMPARE(hardwareText("ram", d), QString("24 GB"));  // mixed: no type
    }

    void ramFallsBackToTheTotalWhenModulesAreNotKnown()
    {
        QJsonObject d = pc();
        QJsonObject mem = d["memory"].toObject();
        mem["modules_known"] = false;  // Linux before the helper has read the tables
        d["memory"] = mem;
        QCOMPARE(hardwareText("ram", d), QString("31.5 GB"));
        d["memory"] = QJsonObject{};
        QCOMPARE(hardwareText("ram", d), QString());
    }

    void storageShowsThePickedDrive()
    {
        QCOMPARE(hardwareText("storage", pc(), "C:"), QString("1 TB NVMe"));
        QCOMPARE(hardwareText("storage", pc(), "D:"), QString("512 GB SSD"));
        QCOMPARE(hardwareText("storage", pc(), "E:"), QString("4 TB HDD"));
        // Nothing picked, or a pick this snapshot doesn't have: the first drive that names its model.
        QCOMPARE(hardwareText("storage", pc()), QString("1 TB NVMe"));
        QCOMPARE(hardwareText("storage", pc(), "Z:"), QString("1 TB NVMe"));
        QJsonObject d = pc();
        d["storage"] = QJsonArray{};
        QCOMPARE(hardwareText("storage", d, "C:"), QString());
    }

    void gpuShowsThePickedGpu()
    {
        QCOMPARE(hardwareText("gpu", pc()), QString("Intel Arc 140V GPU"));
        QCOMPARE(hardwareText("gpu", pc(), "Made-up Discrete 9000"), QString("Made-up Discrete 9000"));
        QJsonObject d = pc();
        d["gpus"] = QJsonArray{};
        QCOMPARE(hardwareText("gpu", d), QString());
    }

    void npuAndTheFixedWords()
    {
        QCOMPARE(hardwareText("npu", pc()), QString("Intel AI Boost"));
        QCOMPARE(hardwareText("ai", pc()), QString("LLM, vision, speech"));
        QCOMPARE(hardwareText("battery", pc()), QString("Runs alone, on battery"));
        QCOMPARE(hardwareText("nonsense", pc()), QString());
        QCOMPARE(hardwareText("npu", QJsonObject{}), QString());
    }

    // §8 item 5: a stored run's text comes from its own snapshot, whatever this PC has.
    void aStoredRunReadsItsOwnSnapshot()
    {
        QJsonObject other;
        other["cpu"] = QJsonObject{{"name", "AMD Ryzen 7 7800X3D 8-Core Processor"}, {"cores", 16}, {"threads", 32}};
        other["storage"] = QJsonArray{volume("/", 2'000'398'934'016.0, "NVMe", "SSD")};
        QCOMPARE(hardwareText("cpu", other), QString("16 cores, 32 threads"));
        QCOMPARE(hardwareText("storage", other, "/"), QString("2 TB NVMe"));
        QCOMPARE(hardwareText("gpu", other), QString());
        QCOMPARE(machineTitle(other), QString("Ryzen 7 7800X3D"));
    }

    void tidyNames_data()
    {
        QTest::addColumn<QString>("raw");
        QTest::addColumn<QString>("title");
        QTest::newRow("intel") << "Intel(R) Core(TM) Ultra 7 268V" << "Core Ultra 7 268V";
        QTest::newRow("intel speed") << "Intel(R) Core(TM) i7-8700K CPU @ 3.70GHz" << "Core i7-8700K";
        QTest::newRow("intel gen") << "12th Gen Intel(R) Core(TM) i5-12400" << "Core i5-12400";
        QTest::newRow("amd cores") << "AMD Ryzen 9 7950X 16-Core Processor" << "Ryzen 9 7950X";
        QTest::newRow("amd gpu") << "AMD RYZEN AI MAX+ 392 w/ Radeon 8060S" << "Ryzen AI Max+ 392";
        QTest::newRow("arm") << "ARM Cortex-A76" << "ARM Cortex-A76";
        QTest::newRow("qualcomm") << "Snapdragon(R) X Elite - X1E78100 - Qualcomm(R) Oryon(TM) CPU"
                                  << QString("Snapdragon X Elite - X1E78100 - Qualcom") + QChar(0x2026);
        QTest::newRow("spaces") << "  Made-up   Processor   9  " << "Made-up Processor 9";
        QTest::newRow("empty") << "" << "";
        QTest::newRow("non-ascii") << "Prozessor Ünïcode 9" << "Prozessor Ünïcode 9";
    }
    void tidyNames()
    {
        QFETCH(QString, raw);
        QFETCH(QString, title);
        QJsonObject d;
        d["cpu"] = QJsonObject{{"name", raw}};
        QCOMPARE(machineTitle(d), title);
    }

    void longNamesEndInAnEllipsis()
    {
        const QString raw = QString("Made-up Processor ") + QString("Very Long Name ").repeated(10);
        QJsonObject d;
        d["cpu"] = QJsonObject{{"name", raw}};
        const QString t = machineTitle(d);
        QVERIFY(t.size() <= 40);
        QVERIFY(t.endsWith(QChar(0x2026)));
        // Never cut a surrogate pair: 40 emoji, and the cut lands between two halves.
        const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80").repeated(60);
        const QString cut = tidyHardwareName(emoji, 40);
        QVERIFY(cut.endsWith(QChar(0x2026)));
        QVERIFY(!cut.at(cut.size() - 2).isHighSurrogate());
    }

    void subtitleLeavesOutWhatIsNotKnown()
    {
        QCOMPARE(machineSubtitle(pc()), QString("Intel Arc 140V GPU · 32 GB · Windows 11"));
        // The header and the RAM card agree, with modules known or not.
        QCOMPARE(hardwareText("ram", pc()).left(5), QString("32 GB"));
        QJsonObject noMods = pc();
        QJsonObject mem = noMods["memory"].toObject();
        mem["modules_known"] = false;
        noMods["memory"] = mem;
        QVERIFY(machineSubtitle(noMods).contains(hardwareText("ram", noMods)));
        QCOMPARE(machineSubtitle(QJsonObject{}), QString());
        QJsonObject d;
        d["os"] = QJsonObject{{"name", "Made-up Linux"}};
        QCOMPARE(machineSubtitle(d), QString("Made-up Linux"));
    }

    void formFactorsAndSmallSizesAreTidy()
    {
        QCOMPARE(tidyFormFactor("Row Of Chips"), QString("soldered"));
        QCOMPARE(tidyFormFactor("row of chips"), QString("soldered"));
        QCOMPARE(tidyFormFactor("SODIMM"), QString("SODIMM"));
        QCOMPARE(tidyFormFactor("dimm"), QString("DIMM"));
        QCOMPARE(tidyFormFactor("Chip"), QString("chip"));
        QCOMPARE(tidyFormFactor("  "), QString());
        QCOMPARE(smallSizeText(128LL << 20), QString("128 MB"));
        QCOMPARE(smallSizeText(1LL << 30), QString("1 GB"));
        QCOMPARE(smallSizeText(16LL << 30), QString("16 GB"));
        QCOMPARE(smallSizeText(1536LL << 20), QString("1.5 GB"));
        QCOMPARE(smallSizeText(0), QString());
    }

    void sizes()
    {
        QCOMPARE(sizeText(1'000'204'886'016.0), QString("1 TB"));
        QCOMPARE(sizeText(1'920'383'410'176.0), QString("1.9 TB"));
        QCOMPARE(sizeText(960'197'124'096.0), QString("960 GB"));
        QCOMPARE(sizeText(0), QString());
        QCOMPARE(sizeText(-5), QString());
    }
};

QTEST_APPLESS_MAIN(TestHardwareText)
#include "tst_hardware_text.moc"
