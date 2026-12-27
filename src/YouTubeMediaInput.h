#pragma once

#include <QList>
#include <QObject>
#include <QTcpServer>
#include <QTimer>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QTcpSocket;

class YouTubeMediaInput : public QObject
{
    Q_OBJECT

public:
    enum Mode {
        Raw,
        StripId3,
        DemuxTsVideo,
        RebaseTs
    };

    explicit YouTubeMediaInput(QNetworkAccessManager &network, QObject *parent = nullptr);
    ~YouTubeMediaInput() override;

    bool listen(const QList<QUrl> &segments, const QByteArray &userAgent, Mode mode = Raw);
    quint16 port() const { return m_server.serverPort(); }
    void stop();

signals:
    void failed(const QString &reason);

private:
    void acceptPlayer();
    void startNextSegment();
    void prefetchNextSegment();
    void pump();
    void fail(const QString &reason);

    QNetworkAccessManager &m_network;
    QTcpServer m_server;
    QTimer m_idleTimer;
    QList<QUrl> m_segments;
    QByteArray m_userAgent;
    QNetworkReply *m_reply = nullptr;
    QNetworkReply *m_nextReply = nullptr;
    int m_nextSegmentIndex = -1;
    QTcpSocket *m_socket = nullptr;
    int m_segmentIndex = 0;
    int m_segmentRetries = 0;
    Mode m_mode = Raw;
    QByteArray m_headerBuf;
    bool m_segmentHeaderParsed = false;
    int m_skipBytes = 0;
    QByteArray m_tsBuf;
    int m_videoPid = -1;
    bool m_hasBasePts = false;
    quint64 m_basePts90k = 0;
};
