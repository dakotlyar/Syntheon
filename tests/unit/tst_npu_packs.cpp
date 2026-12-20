// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU pack table (Phase 4d §2, §3.2). The Intel half is the article 4
// tripwire: the embedded manifest's bytes and its pin are frozen, so these tests
// fail if either changes. No network.
#include "tests/npu/models/manifest.h"
#include "tests/npu/models/packs.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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

    void nullHasNoPack()
    {
        QVERIFY(!packFor(NpuVendor::Null));
    }

    // AMD's pack (amd-1, Phase 4e): published, pinned by its manifest's SHA-256; the embedded manifest hashes to it.
    void amdPinIsTheReleasedManifestAndLoads()
    {
        const PackPin *pin = packFor(NpuVendor::Amd);
        QVERIFY(pin);
        QCOMPARE(pin->tag, QStringLiteral("amd-1"));
        QVERIFY(!isPlaceholderPin(*pin));
        QCOMPARE(pin->manifestSha256, QStringLiteral("ec9f55453a9e25ebb334c46231108b00085291db63dad513135aceebb231054a"));
        QString error;
        QVERIFY2(loadPack(*pin, &error), qPrintable(error));
        QVERIFY(currentPackTags().contains(QStringLiteral("amd-1")));
        // A pin that doesn't match the embedded bytes still fails closed.
        PackPin wrong = *pin;
        wrong.manifestSha256 = QString(63, QLatin1Char('0')) + QLatin1Char('1');
        QVERIFY(!loadPack(wrong, &error));
        QVERIFY2(error.contains(QLatin1String("doesn't match its pin")), qPrintable(error));
    }

    // The embedded amd-1 manifest (built by tools/npu-pack/amd): two models, no detect, every path passing the strict rule, and each
    // model's first file is the one the engine opens.
    void amdManifestIsWellFormedAndHasNoDetectModel()
    {
        const PackPin *pin = packFor(NpuVendor::Amd);
        QVERIFY(pin);
        QString error;
        const std::optional<Pack> pack = packFromBytes(pin->tag, embeddedManifest(*pin), &error);
        QVERIFY2(pack, qPrintable(error));
        QCOMPARE(pack->manifest.pack_version, QStringLiteral("a1"));
        QCOMPARE(pack->manifest.models.size(), 2);
        QCOMPARE(pack->manifest.models.at(0).workload, QStringLiteral("classify"));
        QCOMPARE(pack->manifest.models.at(1).workload, QStringLiteral("llm"));
        QCOMPARE(pack->manifest.models.at(0).files.first().path, QStringLiteral("amd/classify/resnet50-int8/1/ResNet_int.onnx"));
        QCOMPARE(pack->manifest.models.at(1).files.first().path, QStringLiteral("amd/llm/llama-3.2-1b-npu/1/genai_config.json"));
        QSet<QString> assets;
        for (const ManifestModel &m : pack->manifest.models) {
            QCOMPARE(m.vendor, QStringLiteral("amd"));
            for (const ManifestFile &f : m.files) {
                QVERIFY2(!assetName(f.path).isEmpty(), qPrintable(f.path));
                QVERIFY(f.size > 0);   // a release can't carry an empty file, and the manifest refuses one
                QVERIFY(!assets.contains(assetName(f.path)));
                assets.insert(assetName(f.path));
            }
        }
        // The Llama licence travels with the model's files.
        bool licence = false;
        for (const ManifestFile &f : pack->manifest.models.at(1).files)
            licence = licence || f.path.endsWith(QLatin1String("/LICENSE.txt"));
        QVERIFY(licence);
    }

    // --- Qualcomm's pack (qualcomm-1): published, pinned by its manifest's SHA-256. -------

    void qualcommPinIsTheReleasedManifestAndLoads()
    {
        const PackPin *pin = packFor(NpuVendor::Qualcomm);
        QVERIFY(pin);
        QCOMPARE(pin->tag, QStringLiteral("qualcomm-1"));
        QVERIFY(!isPlaceholderPin(*pin));
        QCOMPARE(pin->manifestSha256, QStringLiteral("13971567515454612eee678ae1444ffad8313382f6682037fb720efd2023e721"));
        QString error;
        QVERIFY2(loadPack(*pin, &error), qPrintable(error));   // the embedded manifest hashes to the pin
        QVERIFY(!isPlaceholderPin(*packFor(NpuVendor::Intel)));
        QVERIFY(currentPackTags().contains(QStringLiteral("qualcomm-1")));
    }

    void anAllZeroPinStillFailsClosed()
    {
        PackPin zero = *packFor(NpuVendor::Qualcomm);
        zero.manifestSha256 = QString(64, QLatin1Char('0'));
        QVERIFY(isPlaceholderPin(zero));
        QString error;
        QVERIFY(!loadPack(zero, &error));
        QVERIFY2(error.contains(QLatin1String("isn't released yet")), qPrintable(error));
    }

    void qualcommManifestIsWellFormedAndItsPathsPassTheStrictRule()
    {
        const PackPin *pin = packFor(NpuVendor::Qualcomm);
        QVERIFY(pin);
        QString error;
        const std::optional<Pack> pack = packFromBytes(pin->tag, embeddedManifest(*pin), &error);
        QVERIFY2(pack, qPrintable(error));
        QCOMPARE(pack->manifest.pack_version, QStringLiteral("q1"));
        QCOMPARE(pack->manifest.models.size(), 3);
        const QStringList firstSuffix = {QStringLiteral(".onnx"), QStringLiteral(".onnx"), QStringLiteral(".gguf")};   // the file the engine opens
        const QStringList workloads = {QStringLiteral("classify"), QStringLiteral("detect"), QStringLiteral("llm")};
        qint64 total = 0;
        QSet<QString> assets;
        for (int i = 0; i < 3; ++i) {
            const ManifestModel &m = pack->manifest.models.at(i);
            QCOMPARE(m.vendor, QStringLiteral("qualcomm"));
            QCOMPARE(m.workload, workloads.at(i));
            QVERIFY2(m.files.first().path.endsWith(firstSuffix.at(i)), qPrintable(m.files.first().path));
            QStringList names;
            for (const ManifestFile &f : m.files) {
                names << f.path.section(QLatin1Char('/'), -1);
                QString why;
                QVERIFY2(isStrictPackPath(f.path, &why), qPrintable(f.path + QStringLiteral(": ") + why));
                const QString asset = assetName(f.path);
                QVERIFY2(!asset.isEmpty(), qPrintable(f.path));
                QVERIFY(!assets.contains(asset.toLower()));
                assets.insert(asset.toLower());
                total += f.size;
            }
            QVERIFY(names.contains(QStringLiteral("check.json")));                 // the known-answer files are in every model
            if (i < 2)
                QVERIFY(names.contains(QStringLiteral("check-input.bin")));
        }
        QCOMPARE(assets.size(), 9);
        QCOMPARE(total, qint64(751567033));
        // The classifier's weights file sits beside its .onnx, where the model names it.
        QStringList classify;
        for (const ManifestFile &f : pack->manifest.models.at(0).files)
            classify << f.path.section(QLatin1Char('/'), -1);
        QVERIFY(classify.contains(QStringLiteral("resnet50.data")));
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
        QTest::newRow("device name") << QStringLiteral("intel/CON/x.bin");
        QTest::newRow("device name with extension") << QStringLiteral("intel/nul.txt");
        QTest::newRow("device name, longer extension") << QStringLiteral("intel/Com1.bin.x");
        QTest::newRow("lpt9") << QStringLiteral("intel/lpt9");
        QTest::newRow("trailing dot") << QStringLiteral("intel/a./x.bin");
        QTest::newRow("trailing dot, file") << QStringLiteral("intel/x.bin.");
        QTest::newRow("underscore after slash") << QStringLiteral("intel/_a/x.bin");
        QTest::newRow("underscore before slash") << QStringLiteral("intel/a_/x.bin");
        QTest::newRow("trailing underscore") << QStringLiteral("intel/x.bin_");
    }

    void badPathsAreRefused()
    {
        QFETCH(QString, path);
        QString error;
        QVERIFY(assetName(path, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(!isStrictPackPath(path));   // the one rule behind the parser, assetName, check() and localPath()
        QVERIFY(assetUrl(QString(), QStringLiteral("intel-2"), path).isEmpty());
    }

    // The same rule is the manifest parser's: a pack that lists such a path is refused whole.
    void theManifestParserUsesTheSameRule()
    {
        const auto manifestWith = [](const QStringList &paths) {
            QJsonArray files;
            for (const QString &p : paths)
                files.append(QJsonObject{{QStringLiteral("path"), p},
                                         {QStringLiteral("size"), 3},
                                         {QStringLiteral("sha256"), QString(64, QLatin1Char('a'))}});
            const QJsonObject model{{QStringLiteral("id"), QStringLiteral("m")},
                                    {QStringLiteral("vendor"), QStringLiteral("intel")},
                                    {QStringLiteral("workload"), QStringLiteral("classify")},
                                    {QStringLiteral("precision"), QStringLiteral("INT8")},
                                    {QStringLiteral("files"), files}};
            return QJsonDocument(QJsonObject{{QStringLiteral("schema"), 1},
                                             {QStringLiteral("pack_version"), QStringLiteral("9")},
                                             {QStringLiteral("models"), QJsonArray{model}}})
                .toJson();
        };
        QString error;
        QVERIFY(packFromBytes(QStringLiteral("t"), manifestWith({QStringLiteral("intel/a/x.bin")}), &error));
        for (const char *bad : {"intel/CON/x.bin", "intel/aux.txt", "intel/a./x", "intel/_a/x", "intel/a_/x", "intel/a__b/x", "intel/a:b/x",
                                "intel\\a\\x"})
            QVERIFY2(!packFromBytes(QStringLiteral("t"), manifestWith({QString::fromLatin1(bad)}), &error), bad);
        // Two paths that differ only in case are one file on Windows and macOS.
        QVERIFY(!packFromBytes(QStringLiteral("t"), manifestWith({QStringLiteral("intel/a/X.bin"), QStringLiteral("intel/a/x.bin")}), &error));
        QVERIFY(error.contains(QLatin1StringView("ignoring case")));
        for (const QString &p : kIntelPaths)
            QVERIFY2(isStrictPackPath(p), qPrintable(p));
    }

    // --- Nothing secret in a URL that is shown or logged (§14, M1) ---

    void urlsAreRedactedEverywhereTheyAreShown()
    {
        const QUrl u(QStringLiteral("https://user:token@host.example.com/a/b.bin?sig=abc&x=1#frag"));
        QCOMPARE(redactedUrl(u), QStringLiteral("https://host.example.com/a/b.bin"));
        const QString text = QStringLiteral("Error transferring https://user:token@host.example.com/a/b.bin?sig=abc&x=1 - server replied: Forbidden (see http://h/p?q=1)");
        const QString out = redactUrls(text);
        QVERIFY2(!out.contains(QLatin1StringView("token")) && !out.contains(QLatin1StringView("sig=")) && !out.contains(QLatin1StringView("user:")), qPrintable(out));
        QVERIFY(out.contains(QLatin1StringView("https://host.example.com/a/b.bin")));
        QVERIFY(out.contains(QLatin1StringView("server replied: Forbidden")));
        // The address typed in Settings goes through the same filter when it is refused.
        QString error;
        QVERIFY(!validPackSource(QStringLiteral("ftp://user:token@host.example.com/p?sig=abc"), &error));
        QVERIFY2(!error.contains(QLatin1StringView("token")) && !error.contains(QLatin1StringView("sig=")), qPrintable(error));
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
        QVERIFY(validPackSource(QStringLiteral("file:///srv/my packs/p")));   // spaces, as typed
        QCOMPARE(assetUrl(QStringLiteral("file:///srv/my packs"), QStringLiteral("intel-2"), kIntelPaths.at(1)).toLocalFile(),
                 QStringLiteral("/srv/my packs/intel-2/intel__classify__resnet50-int8__1__resnet50.bin"));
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
