#include "YouTubeMediaInput.h"
#include "YouTubeTls.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTcpSocket>
#include <syslog.h>

namespace {
constexpr qint64 kBufferBytes = 256 * 1024;
}

YouTubeMediaInput::YouTubeMediaInput(QNetworkAccessManager &network, QObject *parent)
    : QObject(parent), m_network(network)
{
    m_idleTimer.setSingleShot(true);
    m_idleTimer.setInterval(30000);
    connect(&m_idleTimer, &QTimer::timeout, this, [this]() {
        if (m_segmentRetries < 2 && m_socket && m_segmentIndex < m_segments.size()) {
            if (m_reply) {
                disconnect(m_reply, nullptr, this, nullptr);
                m_reply->abort();
                m_reply->deleteLater();
                m_reply = nullptr;
            }
            ++m_segmentRetries;
            startNextSegment();
            return;
        }
        fail(QStringLiteral("Tiempo de espera agotado al recibir el stream"));
    });
    connect(&m_server, &QTcpServer::newConnection, this, &YouTubeMediaInput::acceptPlayer);
}

YouTubeMediaInput::~YouTubeMediaInput()
{
    stop();
}

bool YouTubeMediaInput::listen(const QList<QUrl> &segments, const QByteArray &userAgent, Mode mode)
{
    stop();
    if (segments.isEmpty())
        return false;
    for (const QUrl &url : segments) {
        if (url.scheme() != QStringLiteral("https") || !url.host().endsWith(QStringLiteral(".googlevideo.com")))
            return false;
    }
    m_segments = segments;
    m_userAgent = userAgent;
    m_mode = mode;
    m_segmentIndex = 0;
    m_segmentRetries = 0;
    return m_server.listen(QHostAddress::LocalHost);
}

void YouTubeMediaInput::acceptPlayer()
{
    m_socket = m_server.nextPendingConnection();
    m_server.close();
    connect(m_socket, &QTcpSocket::bytesWritten, this, &YouTubeMediaInput::pump);
    connect(m_socket, &QTcpSocket::disconnected, this, &YouTubeMediaInput::stop);

    m_segmentIndex = 0;
    m_segmentRetries = 0;
    startNextSegment();
}

void YouTubeMediaInput::startNextSegment()
{
    if (!m_socket)
        return;
    if (m_segmentIndex >= m_segments.size()) {
        m_idleTimer.stop();
        m_socket->disconnectFromHost();
        return;
    }

    m_headerBuf.clear();
    m_segmentHeaderParsed = false;
    m_skipBytes = 0;
    m_tsBuf.clear();

    const QUrl &url = m_segments.at(m_segmentIndex);
    QNetworkRequest request = youtubeHttpsRequest(url);
    request.setRawHeader("User-Agent", m_userAgent);
    m_reply = m_network.get(request);
    m_reply->setReadBufferSize(kBufferBytes);
    connect(m_reply, &QNetworkReply::readyRead, this, &YouTubeMediaInput::pump);
    connect(m_reply, &QNetworkReply::finished, this, &YouTubeMediaInput::pump);
    m_idleTimer.start();
}

void YouTubeMediaInput::pump()
{
    if (!m_socket || !m_reply)
        return;

    const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (m_reply->error() != QNetworkReply::NoError || status >= 400) {
        const auto code = m_reply->error();
        const QString host = m_reply->url().host();
        syslog(LOG_WARNING, "Media stream from %s: HTTP=%d Qt error=%d", qPrintable(host), status, int(code));
        fail(status >= 400 ? QStringLiteral("El servidor de video respondió HTTP %1").arg(status)
                           : QStringLiteral("Falló la descarga del stream (código %1)").arg(code));
        return;
    }

    const qint64 room = kBufferBytes - m_socket->bytesToWrite();
    if (room > 0 && m_reply->bytesAvailable() > 0) {
        QByteArray data = m_reply->read(room);
        if (m_mode == StripId3) {
            if (!m_segmentHeaderParsed) {
                m_headerBuf.append(data);
                data.clear();
                if (m_headerBuf.size() >= 10 || m_reply->isFinished()) {
                    if (m_headerBuf.size() >= 10 &&
                        m_headerBuf.at(0) == 'I' && m_headerBuf.at(1) == 'D' && m_headerBuf.at(2) == '3') {
                        int id3Total = 10 +
                            (((static_cast<uchar>(m_headerBuf.at(6)) & 0x7f) << 21) |
                             ((static_cast<uchar>(m_headerBuf.at(7)) & 0x7f) << 14) |
                             ((static_cast<uchar>(m_headerBuf.at(8)) & 0x7f) << 7) |
                             (static_cast<uchar>(m_headerBuf.at(9)) & 0x7f));
                        if (static_cast<uchar>(m_headerBuf.at(5)) & 0x10)
                            id3Total += 10;
                        if (m_headerBuf.size() >= id3Total) {
                            data = m_headerBuf.mid(id3Total);
                            m_skipBytes = 0;
                        } else {
                            m_skipBytes = id3Total - m_headerBuf.size();
                        }
                    } else {
                        data = m_headerBuf;
                        m_skipBytes = 0;
                    }
                    m_headerBuf.clear();
                    m_segmentHeaderParsed = true;
                }
            }
            if (m_skipBytes > 0 && !data.isEmpty()) {
                if (data.size() <= m_skipBytes) {
                    m_skipBytes -= data.size();
                    data.clear();
                } else {
                    data = data.mid(m_skipBytes);
                    m_skipBytes = 0;
                }
            }
        } else if (m_mode == DemuxTsVideo) {
            m_tsBuf.append(data);
            data.clear();
            int off = 0;
            const int len = m_tsBuf.size();
            const uchar *raw = reinterpret_cast<const uchar *>(m_tsBuf.constData());
            while (len - off >= 188) {
                if (raw[off] != 0x47) {
                    const int sync = m_tsBuf.indexOf(char(0x47), off + 1);
                    if (sync < 0) {
                        off = len;
                        break;
                    }
                    off = sync;
                    continue;
                }
                const uchar *pkt = raw + off;
                off += 188;
                const bool pusi = (pkt[1] & 0x40) != 0;
                const int pid = ((pkt[1] & 0x1f) << 8) | pkt[2];
                const int afc = (pkt[3] >> 4) & 3;
                if (!(afc & 1) || pid == 0 || pid == 0x1fff)
                    continue;
                int pos = 4;
                if (afc & 2)
                    pos = 5 + pkt[4];
                if (pos >= 188)
                    continue;
                if (pusi && pos + 9 <= 188 && pkt[pos] == 0x00 && pkt[pos + 1] == 0x00 && pkt[pos + 2] == 0x01) {
                    const uchar streamId = pkt[pos + 3];
                    if (m_videoPid < 0 && streamId >= 0xe0 && streamId <= 0xef)
                        m_videoPid = pid;
                    if (pid == m_videoPid)
                        pos += 9 + pkt[pos + 8];
                }
                if (pid == m_videoPid && pos < 188)
                    data.append(reinterpret_cast<const char *>(pkt + pos), 188 - pos);
            }
            if (off > 0)
                m_tsBuf.remove(0, off);
        }
        if (!data.isEmpty() && m_socket->write(data) != data.size()) {
            fail(QStringLiteral("Se cerró la conexión con el reproductor"));
            return;
        }
    }

    if (m_reply->isFinished() && m_reply->bytesAvailable() == 0) {
        QNetworkReply *doneReply = m_reply;
        m_reply = nullptr;
        disconnect(doneReply, nullptr, this, nullptr);
        doneReply->deleteLater();

        m_segmentRetries = 0;
        ++m_segmentIndex;
        startNextSegment();
    } else if (m_reply->bytesAvailable() > 0 || m_socket->bytesToWrite() > 0 || m_reply->isFinished()) {
        m_idleTimer.stop();
    } else {
        m_idleTimer.start();
    }
}

void YouTubeMediaInput::stop()
{
    m_server.close();
    m_idleTimer.stop();
    m_segments.clear();
    m_segmentIndex = 0;
    m_segmentRetries = 0;
    m_mode = Raw;
    m_headerBuf.clear();
    m_segmentHeaderParsed = false;
    m_skipBytes = 0;
    m_tsBuf.clear();
    m_videoPid = -1;
    if (m_socket) {
        disconnect(m_socket, nullptr, this, nullptr);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    if (m_reply) {
        disconnect(m_reply, nullptr, this, nullptr);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
}

void YouTubeMediaInput::fail(const QString &reason)
{
    stop();
    emit failed(reason);
}
