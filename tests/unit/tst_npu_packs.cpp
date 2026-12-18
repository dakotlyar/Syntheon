// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU pack table (Phase 4d §2, §3.2). The Intel half is the article 4
// tripwire: the embedded manifest's bytes and its pin are frozen, so these tests
// fail if either changes. No network.
#include "tests/npu/models/manifest.h"
#include "tests/npu/models/packs.h"

#include <QCryptographicHash>
#include <QSet>
#include <QTest>
#include <QUrl>

using namespace sb::npu;

namespace {

// The frozen Intel pin (pack_version "2", calibrated 2026-11-22), written out
// here so a change to packs.cpp alone can't pass.
const QString kIntelPin = QStringLiteral("49c667e586648da8e80f161e9173c4494f27452eb607221834a951a50e8bf6dd");
constexpr qint64 kIntelManifestBytes = 3668;
constexpr qint64 kIntelPackBytes = 668881672;

const QStringList kIntelPaths = {
    QStringLiteral("intel/classify/resnet50-int8/1/resnet50.xml"),
    QStringLiteral("intel/classify/resnet50-int8/1/resnet50.bin"),
    QStringLiteral("intel/detect/yolov8n-int8/1/yolov8n.xml"),
    QStringLiteral("intel/detect/yolov8n-int8/1/yolov8n.bin"),
    QStringLiteral("intel/llm/llm-1b-int4/1/openvino_model.xml"),
    QStringLiteral("intel/llm/llm-1b-int4/1/openvino_model.bin"),
    QStringLiteral("intel/llm/llm-1b-int4/1/openvino_tokenizer.xml"),
    QStringLiteral("intel/llm/llm-1b-int4/1/openvino_tokenizer.bin"),
    QStringLiteral("intel/llm/llm-1b-int4/1/openvino_detokenizer.xml"),
    QStringLiteral("intel/llm/llm-1b-int4/1/openvino_detokenizer.bin"),
    QStringLiteral("intel/llm/llm-1b-int4/1/openvino_config.json"),
    QStringLiteral("intel/llm/llm-1b-int4/1/config.json"),
    QStringLiteral("intel/llm/llm-1b-int4/1/generation_config.json"),
    QStringLiteral("intel/llm/llm-1b-int4/1/tokenizer.json"),
    QStringLiteral("intel/llm/llm-1b-int4/1/tokenizer_config.json"),
    QStringLiteral("intel/llm/llm-1b-int4/1/chat_template.jinja"),
};

} // namespace

class TestNpuPacks : public QObject
{
    Q_OBJECT

private slots:
    // --- Article 4: Intel's bytes and pin do not move -------------------------

    void intelPinIsTheFrozenString()
    {
        const PackPin *pin = packFor(NpuVendor::Intel);
        QVERIFY(pin);
        QCOMPARE(pin->manifestSha256, kIntelPin);
        QCOMPARE(pin->tag, QStringLiteral("intel-2"));
    }

    void embeddedIntelManifestHashesToThePin()
    {
        const PackPin *pin = packFor(NpuVendor::Intel);
        QVERIFY(pin);
        const QByteArray bytes = embeddedManifest(*pin);
        QCOMPARE(bytes.size(), kIntelManifestBytes);
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()), kIntelPin);
    }

    void intelPackContents()
    {
        QString error;
        const std::optional<Pack> pack = loadPack(*packFor(NpuVendor::Intel), &error);
        QVERIFY2(pack, qPrintable(error));
        QCOMPARE(pack->tag, QStringLiteral("intel-2"));
        QCOMPARE(pack->manifest.pack_version, QStringLiteral("2"));
        QStringList paths;
        qint64 total = 0;
        for (const ManifestModel &m : pack->manifest.models) {
            QCOMPARE(m.vendor, QStringLiteral("intel"));
            for (const ManifestFile &f : m.files) {
                paths << f.path;
                total += f.size;
            }
        }
        QCOMPARE(paths, kIntelPaths);
        QCOMPARE(total, kIntelPackBytes);
    }

    void aWrongPinFailsClosed()
    {
        PackPin bad = *packFor(NpuVendor::Intel);
        bad.manifestSha256 = QString(64, QLatin1Char('0'));
        QString error;
        QVERIFY(!loadPack(bad, &error));
        QVERIFY(error.contains(QLatin1StringView("pin")));
    }

    void aMissingResourceFailsClosed()
    {
        PackPin bad = *packFor(NpuVendor::Intel);
        bad.manifestResource = QStringLiteral(":/syntheon/npu-packs/nope.json");
        QString error;
        QVERIFY(!loadPack(bad, &error));
        QVERIFY(!error.isEmpty());
    }

    void aWrongManifestIsRejected()
    {
        QString error;
        QVERIFY(!packFromBytes(QStringLiteral("x-1"), "not json", &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!packFromBytes(QStringLiteral("x-1"), R"({"schema":2,"pack_version":"1","models":[]})", &error));
    }

    void otherVendorsHaveNoPackYet()
    {
        QVERIFY(!packFor(NpuVendor::Qualcomm));
        QVERIFY(!packFor(NpuVendor::Amd));
        QVERIFY(!packFor(NpuVendor::Null));
    }

    // --- The asset-name rule ----------------------------------------------------

    void allSixteenIntelPathsMapAndAreUnique()
    {
        QCOMPARE(kIntelPaths.size(), 16);
        QSet<QString> seen;
        for (const QString &p : kIntelPaths) {
            QString error;
            const QString asset = assetName(p, &error);
            QVERIFY2(!asset.isEmpty(), qPrintable(p + QStringLiteral(": ") + error));
            QVERIFY(!asset.contains(QLatin1Char('/')));
            QCOMPARE(QString(asset).replace(QStringLiteral("__"), QStringLiteral("/")), p);   // reversible
            QVERIFY(!seen.contains(asset));
            seen.insert(asset);
        }
        QCOMPARE(assetName(kIntelPaths.first()),
                 QStringLiteral("intel__classify__resnet50-int8__1__resnet50.xml"));
        QCOMPARE(assetName(kIntelPaths.last()), QStringLiteral("intel__llm__llm-1b-int4__1__chat_template.jinja"));
    }

    void everyManifestPathInTheEmbeddedPackMaps()
    {
        const std::optional<Pack> pack = loadPack(*packFor(NpuVendor::Intel), nullptr);
        QVERIFY(pack);
        for (const ManifestModel &m : pack->manifest.models)
            for (const ManifestFile &f : m.files)
                QVERIFY2(!assetName(f.path).isEmpty(), qPrintable(f.path));
    }

    void badPathsAreRefused_data()
    {
        QTest::addColumn<QString>("path");
        QTest::newRow("empty") << QString();
        QTest::newRow("double underscore") << QStringLiteral("intel/a__b/1/x.bin");
        QTest::newRow("underscores run") << QStringLiteral("intel/a___b.bin");
        QTest::newRow("absolute") << QStringLiteral("/intel/x.bin");
        QTest::newRow("dotdot") << QStringLiteral("intel/../x.bin");
        QTest::newRow("dot") << QStringLiteral("intel/./x.bin");
        QTest::newRow("empty component") << QStringLiteral("intel//x.bin");
        QTest::newRow("trailing slash") << QStringLiteral("intel/x/");
        QTest::newRow("space") << QStringLiteral("intel/a b.bin");
        QTest::newRow("backslash") << QStringLiteral("intel\\x.bin");
        QTest::newRow("percent") << QStringLiteral("intel/a%2fb.bin");
        QTest::newRow("colon") << QStringLiteral("c:/x.bin");
        QTest::newRow("question mark") << QStringLiteral("intel/x.bin?a=b");
        QTest::newRow("non-ascii") << QStringLiteral("intel/caf\u00e9.bin");
        QTest::newRow("newline") << QStringLiteral("intel/x.bin\n");
    }

    void badPathsAreRefused()
    {
        QFETCH(QString, path);
        QString error;
        QVERIFY(assetName(path, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(assetUrl(QString(), QStringLiteral("intel-2"), path).isEmpty());
    }

    // --- The URL rule ----------------------------------------------------------

    void defaultUrlIsGitHubReleaseDownload()
    {
        QCOMPARE(defaultPackBase(), QStringLiteral("https://github.com/dakotlyar/syntheon-packs/releases/download"));
        QCOMPARE(assetUrl(QString(), QStringLiteral("intel-2"), kIntelPaths.first()).toString(),
                 QStringLiteral("https://github.com/dakotlyar/syntheon-packs/releases/download/intel-2/"
                                "intel__classify__resnet50-int8__1__resnet50.xml"));
    }

    void overrideUsesTheSameFlatLayout()
    {
        QCOMPARE(assetUrl(QStringLiteral("https://mirror.example.com/packs"), QStringLiteral("intel-2"), kIntelPaths.at(1))
                     .toString(),
                 QStringLiteral("https://mirror.example.com/packs/intel-2/intel__classify__resnet50-int8__1__resnet50.bin"));
        // A trailing slash on the override makes no difference.
        QCOMPARE(assetUrl(QStringLiteral("https://mirror.example.com/packs/"), QStringLiteral("intel-2"), kIntelPaths.at(1)),
                 assetUrl(QStringLiteral("https://mirror.example.com/packs"), QStringLiteral("intel-2"), kIntelPaths.at(1)));
        const QUrl f = assetUrl(QStringLiteral("file:///srv/packs"), QStringLiteral("intel-2"), kIntelPaths.at(1));
        QVERIFY(f.isLocalFile());
        QCOMPARE(f.toLocalFile(), QStringLiteral("/srv/packs/intel-2/intel__classify__resnet50-int8__1__resnet50.bin"));
    }

    void aLiteralPercentInAFileSourceSurvives()
    {
        const QUrl f = assetUrl(QUrl::fromLocalFile(QStringLiteral("/srv/100%/packs")).toString(),
                                QStringLiteral("intel-2"), kIntelPaths.at(1));
        QCOMPARE(f.toLocalFile(), QStringLiteral("/srv/100%/packs/intel-2/intel__classify__resnet50-int8__1__resnet50.bin"));
    }

    void sourceValidation()
    {
        QVERIFY(validPackSource(QString()));
        QVERIFY(validPackSource(QStringLiteral("  ")));
        QVERIFY(validPackSource(QStringLiteral("https://mirror.example.com/p")));
        QVERIFY(validPackSource(QStringLiteral("file:///srv/p")));
        QVERIFY(validPackSource(QStringLiteral("http://127.0.0.1:8080/p")));   // loopback only
        QVERIFY(validPackSource(QStringLiteral("http://localhost:8080/p")));
        QString error;
        QVERIFY(!validPackSource(QStringLiteral("http://mirror.example.com/p"), &error));   // cleartext off the PC
        QVERIFY(error.contains(QLatin1StringView("https://")));
        QVERIFY(!validPackSource(QStringLiteral("mirror.example.com/p")));
        QVERIFY(!validPackSource(QStringLiteral("ftp://mirror.example.com/p")));
        QVERIFY(!validPackSource(QStringLiteral("https:///nohost")));
    }
};

QTEST_GUILESS_MAIN(TestNpuPacks)
#include "tst_npu_packs.moc"
