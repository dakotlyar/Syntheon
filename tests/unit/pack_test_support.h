// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Shared by the pack tests: a three-file fixture pack (the same shape as the real
// one, small) and a tiny HTTP server on 127.0.0.1. The server lives on the test's
// thread, so whatever is waiting (the fetcher's event loop, QTRY_*) serves it.

#include "tests/npu/models/pack_fetcher.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

#include <functional>

namespace packtest {

using namespace sb::npu;

const QString kTag = QStringLiteral("intel-2");
const QString kPackVersion = QStringLiteral("1");
const QString kVendor = QStringLiteral("intel");

// Deterministic, non-repeating bytes.
inline QByteArray content(int seed, int n)
{
    QByteArray b(n, Qt::Uninitialized);
    quint32 x = quint32(seed) * 2654435761u + 12345u;
    for (int i = 0; i < n; ++i) {
        x = x * 1664525u + 1013904223u;
        b[i] = char(x >> 24);
    }
    return b;
}

inline QByteArray sha256Hex(const QByteArray &b)
{
    return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex();
}

struct Fixture {
    QMap<QString, QByteArray> files;   // manifest path -> bytes, in manifest order below
    QStringList order;
    Pack pack;
    qint64 total = 0;

    QString asset(const QString &path) const { return assetName(path); }
};

const QString kSmall = QStringLiteral("intel/classify/m/1/a.xml");
const QString kBig = QStringLiteral("intel/classify/m/1/a.bin");
const QString kDetect = QStringLiteral("intel/detect/d/1/d.bin");

inline Fixture makeFixture()
{
    Fixture f;
    f.files.insert(kSmall, content(1, 8000));
    f.files.insert(kBig, content(2, 400000));
    f.files.insert(kDetect, content(3, 50000));
    f.order = {kSmall, kBig, kDetect};
    const auto fileJson = [&](const QString &p) {
        return QJsonObject{{QStringLiteral("path"), p},
                           {QStringLiteral("size"), f.files.value(p).size()},
                           {QStringLiteral("sha256"), QString::fromLatin1(sha256Hex(f.files.value(p)))}};
    };
    const QJsonObject classify{{QStringLiteral("id"), QStringLiteral("m")},
                               {QStringLiteral("vendor"), kVendor},
                               {QStringLiteral("workload"), QStringLiteral("classify")},
                               {QStringLiteral("precision"), QStringLiteral("INT8")},
                               {QStringLiteral("files"), QJsonArray{fileJson(kSmall), fileJson(kBig)}}};
    const QJsonObject detect{{QStringLiteral("id"), QStringLiteral("d")},
                             {QStringLiteral("vendor"), kVendor},
                             {QStringLiteral("workload"), QStringLiteral("detect")},
                             {QStringLiteral("precision"), QStringLiteral("INT8")},
                             {QStringLiteral("files"), QJsonArray{fileJson(kDetect)}}};
    const QJsonObject root{{QStringLiteral("schema"), 1},
                           {QStringLiteral("pack_version"), kPackVersion},
                           {QStringLiteral("models"), QJsonArray{classify, detect}}};
    f.pack = *packFromBytes(kTag, QJsonDocument(root).toJson(QJsonDocument::Compact), nullptr);
    for (const QString &p : f.order)
        f.total += f.files.value(p).size();
    return f;
}

// --- A tiny HTTP server ---------------------------------------------------------

struct Req {
    QString path;
    qint64 rangeStart = -1;
    QByteArray rangeHeader;
    QByteArray acceptEncoding;
};

inline void send(QTcpSocket *s, int status, const QByteArray &reason, const QByteArray &extraHeaders,
          const QByteArray &body, qint64 declaredLength = -1)
{
    QByteArray h = "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n";
    h += "Connection: close\r\n";
    h += "Content-Length: " + QByteArray::number(declaredLength >= 0 ? declaredLength : body.size()) + "\r\n";
    h += extraHeaders;
    h += "\r\n";
    s->write(h);
    s->write(body);
}

// Serves `bytes` with Range support. `cut` >= 0: send only that many body bytes
// and then `hold` (leave the socket open and silent) or drop the connection.
inline void serveBytes(QTcpSocket *s, const Req &r, const QByteArray &bytes, bool honorRange, qint64 cut, bool hold)
{
    int status = 200;
    QByteArray reason = "OK", extra, body = bytes;
    if (honorRange && r.rangeStart >= 0) {
        if (r.rangeStart >= bytes.size()) {
            send(s, 416, "Range Not Satisfiable", "Content-Range: bytes */" + QByteArray::number(bytes.size()) + "\r\n", {});
            s->disconnectFromHost();
            return;
        }
        status = 206;
        reason = "Partial Content";
        body = bytes.mid(r.rangeStart);
        extra = "Content-Range: bytes " + QByteArray::number(r.rangeStart) + "-" + QByteArray::number(bytes.size() - 1)
            + "/" + QByteArray::number(bytes.size()) + "\r\n";
    }
    if (cut >= 0 && cut < body.size()) {
        send(s, status, reason, extra, body.left(cut), body.size());
        if (!hold)
            s->disconnectFromHost();
        return;
    }
    send(s, status, reason, extra, body);
    s->disconnectFromHost();
}

class TestServer : public QObject
{
public:
    // Called once per parsed request; owns replying (or not) on the socket.
    std::function<void(const Req &, QTcpSocket *)> handler;
    QList<Req> requests;
    // When set, any connection is answered with these bytes on its first data and
    // closed, whatever it sent (a TLS client gets a non-TLS answer).
    QByteArray rawAnswer;

    TestServer()
    {
        QVERIFY(m_server.listen(QHostAddress::LocalHost, 0));
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_server.nextPendingConnection()) {
                m_sockets.append(s);
                connect(s, &QTcpSocket::readyRead, this, [this, s] {
                    m_buffers[s] += s->readAll();
                    if (!rawAnswer.isEmpty()) {
                        if (!m_handled.contains(s)) {
                            m_handled.insert(s);
                            s->write(rawAnswer);
                            s->disconnectFromHost();
                        }
                        return;
                    }
                    const int end = m_buffers[s].indexOf("\r\n\r\n");
                    if (end < 0 || m_handled.contains(s))
                        return;
                    m_handled.insert(s);
                    const QList<QByteArray> lines = m_buffers[s].left(end).split('\n');
                    Req r;
                    const QList<QByteArray> first = lines.first().trimmed().split(' ');
                    r.path = QString::fromLatin1(first.value(1));
                    for (const QByteArray &line : lines) {
                        if (line.toLower().startsWith("accept-encoding:"))
                            r.acceptEncoding = line.mid(16).trimmed();
                        if (line.toLower().startsWith("range:")) {
                            r.rangeHeader = line.mid(6).trimmed();
                            const QByteArray v = r.rangeHeader;   // "bytes=N-"
                            r.rangeStart = v.mid(6, v.indexOf('-') - 6).toLongLong();
                        }
                    }
                    requests.append(r);
                    if (handler)
                        handler(r, s);
                });
            }
        });
    }
    ~TestServer() override
    {
        for (QTcpSocket *s : std::as_const(m_sockets))
            s->abort();
    }
    quint16 port() const { return m_server.serverPort(); }
    QString base(const QString &prefix = {}) const
    {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(port()).arg(prefix);
    }
    int requestsFor(const QString &suffix) const
    {
        int n = 0;
        for (const Req &r : requests)
            n += r.path.contains(suffix);
        return n;
    }

private:
    QTcpServer m_server;
    QList<QTcpSocket *> m_sockets;
    QHash<QTcpSocket *, QByteArray> m_buffers;
    QSet<QTcpSocket *> m_handled;
};

// A plain origin: /<tag>/<asset>  ->  the fixture's bytes.
inline void serveFixture(TestServer &server, const Fixture &fx, const QString &prefix = {})
{
    server.handler = [&fx, prefix](const Req &r, QTcpSocket *s) {
        for (const QString &p : fx.order)
            if (r.path == prefix + QLatin1Char('/') + kTag + QLatin1Char('/') + fx.asset(p)) {
                serveBytes(s, r, fx.files.value(p), true, -1, false);
                return;
            }
        send(s, 404, "Not Found", {}, "nope");
        s->disconnectFromHost();
    };
}


inline bool writeFlat(const QString &dir, const Fixture &fx, const QString &tamperPath = {})
{
    for (const QString &p : fx.order) {
        const QString full = dir + QLatin1Char('/') + kTag + QLatin1Char('/') + fx.asset(p);
        if (!QDir().mkpath(QFileInfo(full).absolutePath()))
            return false;
        QFile f(full);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        QByteArray b = fx.files.value(p);
        if (p == tamperPath)
            b[b.size() / 2] = char(b[b.size() / 2] ^ 0x5a);
        f.write(b);
    }
    return true;
}

// Qt's own warnings, collected for the whole test: the fetcher must never provoke
// one (an aborted or errored reply read after it closed prints a harmless but
// ugly line, and none of Qt's lines may reach the user).
QStringList g_qtWarnings;
QtMessageHandler g_oldHandler = nullptr;

} // namespace packtest
