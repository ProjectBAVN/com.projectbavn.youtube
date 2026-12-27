#include "YouTubeMediaInput.h"
#include "YouTubeTls.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTcpSocket>
#include <syslog.h>

namespace {
constexpr qint64 kBufferBytes = 1024 * 1024;

quint64 decodeTs33(const uchar *b)
{
    return (static_cast<quint64>(b[0] & 0x0e) << 29) |
           (static_cast<quint64>(b[1]) << 22) |
           (static_cast<quint64>(b[2] & 0xfe) << 14) |
           (static_cast<quint64>(b[3]) << 7) |
           (static_cast<quint64>(b[4] & 0xfe) >> 1);
}

void encodeTs33(uchar *b, quint64 ts)
{
    const uchar prefix = b[0] & 0xf0;
    b[0] = static_cast<uchar>(prefix | (((ts >> 30) & 0x07) << 1) | 0x01);
    b[1] = static_cast<uchar>((ts >> 22) & 0xff);
    b[2] = static_cast<uchar>((((ts >> 15) & 0x7f) << 1) | 0x01);
    b[3] = static_cast<uchar>((ts >> 7) & 0xff);
    b[4] = static_cast<uchar>(((ts & 0x7f) << 1) | 0x01);
}

quint64 rebaseTs33(quint64 ts, quint64 base)
{
    qint64 diff = static_cast<qint64>((ts - base) & 0x1FFFFFFFFULL);
    if (diff > 0x100000000LL)
        diff -= 0x200000000LL;
    if (diff < 0)
        diff = 0;
    return static_cast<quint64>(diff) & 0x1FFFFFFFFULL;
}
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
            if (m_nextReply) {
                disconnect(m_nextReply, nullptr, this, nullptr);
                m_nextReply->abort();
                m_nextReply->deleteLater();
                m_nextReply = nullptr;
                m_nextSegmentIndex = -1;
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
    m_hasBasePts = false;
    m_basePts90k = 0;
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

    if (m_nextReply && m_nextSegmentIndex == m_segmentIndex) {
        m_reply = m_nextReply;
        m_nextReply = nullptr;
        m_nextSegmentIndex = -1;
    } else {
        if (m_nextReply) {
            disconnect(m_nextReply, nullptr, this, nullptr);
            m_nextReply->abort();
            m_nextReply->deleteLater();
            m_nextReply = nullptr;
            m_nextSegmentIndex = -1;
        }
        const QUrl &url = m_segments.at(m_segmentIndex);
        QNetworkRequest request = youtubeHttpsRequest(url);
        request.setRawHeader("User-Agent", m_userAgent);
        m_reply = m_network.get(request);
        m_reply->setReadBufferSize(kBufferBytes);
    }

    connect(m_reply, &QNetworkReply::readyRead, this, &YouTubeMediaInput::pump);
    connect(m_reply, &QNetworkReply::finished, this, &YouTubeMediaInput::pump);
    m_idleTimer.start();
    prefetchNextSegment();
    if (m_reply->bytesAvailable() > 0 || m_reply->isFinished())
        pump();
}

void YouTubeMediaInput::prefetchNextSegment()
{
    const int nextIdx = m_segmentIndex + 1;
    if (!m_socket || m_nextReply || nextIdx >= m_segments.size())
        return;

    const QUrl &url = m_segments.at(nextIdx);
    QNetworkRequest request = youtubeHttpsRequest(url);
    request.setRawHeader("User-Agent", m_userAgent);
    m_nextReply = m_network.get(request);
    m_nextReply->setReadBufferSize(kBufferBytes);
    m_nextSegmentIndex = nextIdx;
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
        } else if (m_mode == RebaseTs) {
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
                uchar pkt[188];
                memcpy(pkt, raw + off, 188);
                off += 188;

                const bool pusi = (pkt[1] & 0x40) != 0;
                const int pid = ((pkt[1] & 0x1f) << 8) | pkt[2];
                const int afc = (pkt[3] >> 4) & 3;
                if (pid != 0 && pid != 0x1fff && (afc & 1)) {
                    int pos = 4;
                    if (afc & 2)
                        pos = 5 + pkt[4];
                    if (pusi && pos + 9 <= 188 && pkt[pos] == 0x00 && pkt[pos + 1] == 0x00 &&
                        pkt[pos + 2] == 0x01 && pkt[pos + 3] >= 0xc0) {
                        const uchar ptsFlags = pkt[pos + 7] & 0xc0;
                        if (!m_hasBasePts) {
                            if (ptsFlags == 0xc0 && pos + 19 <= 188) {
                                m_basePts90k = decodeTs33(pkt + pos + 14);
                                m_hasBasePts = true;
                            } else if ((ptsFlags & 0x80) && pos + 14 <= 188) {
                                m_basePts90k = decodeTs33(pkt + pos + 9);
                                m_hasBasePts = true;
                            }
                        }
                        if (m_hasBasePts) {
                            if ((ptsFlags & 0x80) && pos + 14 <= 188)
                                encodeTs33(pkt + pos + 9, rebaseTs33(decodeTs33(pkt + pos + 9), m_basePts90k));
                            if (ptsFlags == 0xc0 && pos + 19 <= 188)
                                encodeTs33(pkt + pos + 14, rebaseTs33(decodeTs33(pkt + pos + 14), m_basePts90k));
                        }
                    }
                }
                if (m_hasBasePts && (afc & 2) && pkt[4] >= 7 && (pkt[5] & 0x10)) {
                    const quint64 pcr =
                        (static_cast<quint64>(pkt[6]) << 25) |
                        (static_cast<quint64>(pkt[7]) << 17) |
                        (static_cast<quint64>(pkt[8]) << 9) |
                        (static_cast<quint64>(pkt[9]) << 1) |
                        (static_cast<quint64>(pkt[10] >> 7) & 1);
                    const quint64 newPcr = rebaseTs33(pcr, m_basePts90k);
                    pkt[6] = static_cast<uchar>((newPcr >> 25) & 0xff);
                    pkt[7] = static_cast<uchar>((newPcr >> 17) & 0xff);
                    pkt[8] = static_cast<uchar>((newPcr >> 9) & 0xff);
                    pkt[9] = static_cast<uchar>((newPcr >> 1) & 0xff);
                    pkt[10] = static_cast<uchar>(((newPcr & 1) << 7) | (pkt[10] & 0x7f));
                }
                data.append(reinterpret_cast<const char *>(pkt), 188);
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
    m_hasBasePts = false;
    m_basePts90k = 0;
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
    if (m_nextReply) {
        disconnect(m_nextReply, nullptr, this, nullptr);
        m_nextReply->abort();
        m_nextReply->deleteLater();
        m_nextReply = nullptr;
    }
    m_nextSegmentIndex = -1;
}

void YouTubeMediaInput::fail(const QString &reason)
{
    stop();
    emit failed(reason);
}
