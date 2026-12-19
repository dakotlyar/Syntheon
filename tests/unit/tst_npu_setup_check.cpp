// SPDX-License-Identifier: GPL-3.0-or-later
// The setup's last step (Phase 4d §14.3): "does the NPU answer", which needs the models. Every model file is checked by its full SHA-256
// before an engine is made (S2: a file of the right size with other contents never reaches a compiler), and a Qualcomm engine gets
// the context a test run gives it, so the check can succeed (it never could: setContext was not called). The Qualcomm engine here is
// the real one, against a fake worker.
#include "app/controllers/npu_setup_controller.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/qualcomm_cache.h"
#include "tests/npu/engine/qualcomm_engine.h"
#include "tests/npu/models/pack_fetcher.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

using namespace sb;
using namespace sb::npu;

namespace {

const QString kSoc = QStringLiteral("Snapdragon(R) X Elite - X1E78100 - Qualcomm(R) Hexagon(TM) NPU");

QByteArray sha(const QByteArray &b) { return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex(); }

struct Seen {
    int inits = 0, contexts = 0;
    LoadedModel initModel;
    EngineContext context;
};

class RecordingEngine final : public INpuEngine
{
public:
    explicit RecordingEngine(Seen *seen = nullptr) : m_seen(seen ? seen : &m_own) {}
    QString backendName() const override { return QStringLiteral("recording"); }
    QString runtimeVersion() const override { return {}; }
    bool init(const LoadedModel &model, QString *) override
    {
        m_seen->inits++;
        m_seen->initModel = model;
        return true;
    }
    bool runWindow(const QString &, const LoadedModel &, Inference &, QString *, const std::function<bool()> &) override { return true; }
    void setContext(const EngineContext &c) override
    {
        m_seen->contexts++;
        m_seen->context = c;
    }

private:
    Seen m_own;
    Seen *m_seen;
};

} // namespace

class TestNpuSetupCheck : public QObject
{
    Q_OBJECT

    QTemporaryDir m_cache;   // the data folder's npu-models
    QTemporaryDir m_root;    // the per-machine folders
    Pack m_pack;
    QMap<QString, QByteArray> m_content;   // by pack path

    void addModel(const QString &workload, const QString &id, const QStringList &names)
    {
        ManifestModel m;
        m.id = id;
        m.vendor = QStringLiteral("qualcomm");
        m.workload = workload;
        m.precision = QStringLiteral("W8A8");
        for (const QString &n : names) {
            const QString path = QStringLiteral("qualcomm/%1/%2/1/%3").arg(workload, id, n);
            const QByteArray content = (workload + n).toUtf8() + QByteArray(100, 'x');
            m_content[path] = content;
            m.files.append({path, content.size(), QString::fromLatin1(sha(content))});
            const QString full = m_cache.filePath(QStringLiteral("npu-models/q1/") + path);
            QDir().mkpath(QFileInfo(full).absolutePath());
            QFile f(full);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(content);
        }
        m_pack.manifest.models.append(m);
    }

    SystemSnapshot snapshot() const
    {
        SystemSnapshot s;
        s.data.insert(QStringLiteral("npus"), QJsonArray{QJsonObject{{QStringLiteral("name"), kSoc}, {QStringLiteral("vendor"), QStringLiteral("Qualcomm")},
                                                                     {QStringLiteral("driver"), QStringLiteral("qcnspmcdm")},
                                                                     {QStringLiteral("driver_version"), QStringLiteral("30.0.219.1000")}}});
        return s;
    }
    NpuDetect detected() const
    {
        NpuDetect d;
        d.vendor = NpuVendor::Qualcomm;
        d.deviceName = kSoc;
        d.driver = QStringLiteral("qcnspmcdm");
        return d;
    }

private slots:
    void init()
    {
        QVERIFY(m_cache.isValid() && m_root.isValid());
        QDir(m_cache.path()).removeRecursively();
        QDir().mkpath(m_cache.path());
        m_pack = Pack{};
        m_pack.tag = QStringLiteral("qualcomm-1");
        m_pack.manifest.schema = 1;
        m_pack.manifest.pack_version = QStringLiteral("q1");
        m_content.clear();
        addModel(QStringLiteral("classify"), QStringLiteral("resnet50-w8a8"), {QStringLiteral("resnet50.onnx"), QStringLiteral("check.json")});
        addModel(QStringLiteral("detect"), QStringLiteral("yolov8n-q1"), {QStringLiteral("yolov8n.onnx"), QStringLiteral("check.json")});
        addModel(QStringLiteral("llm"), QStringLiteral("tinyllama"), {QStringLiteral("tiny.gguf"), QStringLiteral("check.json")});
    }

    // The bug: setContext was never called for the check, so a Qualcomm engine could never start.
    void aQualcommCheckSucceedsWithTheEngineGivenItsContext()
    {
        const auto factory = [&](QString *) {
            QualcommEngineConfig c;
            c.workerPath = QStringLiteral(SB_FAKE_NPUWORKER);
            c.workerArguments = {QStringLiteral("ok")};
            c.runtimeDir = QStringLiteral("/runtime/qnn");
            c.geniexDir = QStringLiteral("/runtime/geniex/lib");
            c.root = m_root.path();
            c.runtimeDigest = QStringLiteral("digest");
            c.environment = QProcessEnvironment::systemEnvironment();
            c.initTimeoutMs = 20000;
            return makeQualcommEngine(c);
        };
        const QString result = npuSetupModelCheck(NpuVendor::Qualcomm, detected(), snapshot(), {}, m_pack, m_cache.path(), factory);
        QVERIFY2(result.isEmpty(), qPrintable(result));
        // The copies the engine made are in the per-machine tree, hashed there.
        QVERIFY(QDir(qualcommStageRoot(m_root.path())).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size() == 3);
        // Without the context (what the check did before) the same engine can't start.
        auto bare = factory(nullptr);
        QString error;
        QVERIFY(!bare->init({}, &error));
        QVERIFY(!error.isEmpty());
    }

    void anIntelCheckGetsTheClassifyModelOnly()
    {
        ManifestModel m;
        m.id = QStringLiteral("resnet50-int8");
        m.vendor = QStringLiteral("intel");
        m.workload = QStringLiteral("classify");
        m.precision = QStringLiteral("INT8");
        const QByteArray body = "xml";
        const QString path = QStringLiteral("intel/classify/resnet50-int8/1/resnet50.xml");
        m.files.append({path, body.size(), QString::fromLatin1(sha(body))});
        m_pack.manifest.models = {m};
        QDir().mkpath(m_cache.filePath(QStringLiteral("npu-models/q1/intel/classify/resnet50-int8/1")));
        QFile f(m_cache.filePath(QStringLiteral("npu-models/q1/") + path));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(body);
        f.close();
        Seen seen;
        NpuDetect d;
        d.vendor = NpuVendor::Intel;
        const QString r = npuSetupModelCheck(NpuVendor::Intel, d, snapshot(), {}, m_pack, m_cache.path(), [&](QString *) { return std::unique_ptr<INpuEngine>(new RecordingEngine(&seen)); });
        QVERIFY2(r.isEmpty(), qPrintable(r));
        QCOMPARE(seen.inits, 1);
        // Intel's engine is given its context too (the copies of §14.3 S4), but only the classify model: the check doesn't copy the LLM.
        QCOMPARE(seen.contexts, 1);
        QCOMPARE(int(seen.context.models.size()), 1);
        QVERIFY(seen.context.models.count(QStringLiteral("classify")));
        QVERIFY(!seen.context.stageModels || seen.context.security != nullptr);   // off on Linux, which isn't elevated
        QVERIFY(seen.initModel.path.endsWith(QStringLiteral("resnet50.xml")));
        QCOMPARE(seen.initModel.files.size(), 1);   // the pins travel with the model
    }

    void anElevatedIntelCheckAsksForCopiesUnderThePerMachineFolder()
    {
        ManifestModel m;
        m.id = QStringLiteral("resnet50-int8");
        m.vendor = QStringLiteral("intel");
        m.workload = QStringLiteral("classify");
        m.precision = QStringLiteral("INT8");
        const QByteArray body = "xml";
        const QString path = QStringLiteral("intel/classify/resnet50-int8/1/resnet50.xml");
        m.files.append({path, body.size(), QString::fromLatin1(sha(body))});
        m_pack.manifest.models = {m};
        QDir().mkpath(m_cache.filePath(QStringLiteral("npu-models/q1/intel/classify/resnet50-int8/1")));
        QFile f(m_cache.filePath(QStringLiteral("npu-models/q1/") + path));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(body);
        f.close();
        Seen seen;
        NpuDetect d;
        d.vendor = NpuVendor::Intel;
        QVERIFY(npuSetupModelCheck(NpuVendor::Intel, d, snapshot(), {}, m_pack, m_cache.path(),
                                   [&](QString *) { return std::unique_ptr<INpuEngine>(new RecordingEngine(&seen)); }, m_root.path(), true).isEmpty());
        QVERIFY(seen.context.stageModels);
        QCOMPARE(seen.context.machineRoot, m_root.path());
    }

    // S2: the size is right and the contents aren't: the engine is never made.
    void aFileOfTheRightSizeWithOtherContentsNeverReachesTheEngine()
    {
        const QString path = m_cache.filePath(QStringLiteral("npu-models/q1/qualcomm/classify/resnet50-w8a8/1/resnet50.onnx"));
        QByteArray changed = m_content.value(QStringLiteral("qualcomm/classify/resnet50-w8a8/1/resnet50.onnx"));
        changed[0] = changed[0] == 'z' ? 'y' : 'z';
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(changed);
        f.close();
        // quickCheck, by size alone, would call this complete.
        const PackFetcher fetcher(m_pack, {}, m_cache.path());
        QCOMPARE(fetcher.quickCheck(QStringLiteral("qualcomm")).missingFiles, 0);
        int made = 0;
        const QString r = npuSetupModelCheck(NpuVendor::Qualcomm, detected(), snapshot(), {}, m_pack, m_cache.path(), [&](QString *) {
            ++made;
            return std::unique_ptr<INpuEngine>(new RecordingEngine);
        });
        QVERIFY(r.isEmpty());   // not a failure of the runtime: the models just aren't there
        QCOMPARE(made, 0);
        // The same for a model that isn't there at all, and for Stop.
        QVERIFY(QFile::remove(path));
        QVERIFY(npuSetupModelCheck(NpuVendor::Qualcomm, detected(), snapshot(), {}, m_pack, m_cache.path(), [&](QString *) { ++made; return std::unique_ptr<INpuEngine>(); }).isEmpty());
        QCOMPARE(made, 0);
        QCOMPARE(npuSetupModelCheck(NpuVendor::Qualcomm, detected(), snapshot(), [] { return true; }, m_pack, m_cache.path(),
                                    [&](QString *) { ++made; return std::unique_ptr<INpuEngine>(); }),
                 QStringLiteral("Cancelled"));
        QCOMPARE(made, 0);
    }

    void anEngineThatCantBeMadeSaysWhy()
    {
        const QString r = npuSetupModelCheck(NpuVendor::Qualcomm, detected(), snapshot(), {}, m_pack, m_cache.path(), [&](QString *e) {
            *e = QStringLiteral("no worker");
            return std::unique_ptr<INpuEngine>();
        });
        QCOMPARE(r, QStringLiteral("no worker"));
    }
};

QTEST_GUILESS_MAIN(TestNpuSetupCheck)
#include "tst_npu_setup_check.moc"
