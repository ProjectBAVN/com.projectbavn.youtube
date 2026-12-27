#pragma once

#include "YouTubeMediaInput.h"

#include <QImage>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QVariantList>

#include <signal.h>
#include <sys/prctl.h>

class YouTubeGstProcess : public QProcess
{
public:
    explicit YouTubeGstProcess(QObject *parent = nullptr) : QProcess(parent) {}

protected:
    void setupChildProcess() override
    {
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    }
};

class YouTubeBackend : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList items READ items NOTIFY itemsChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(QString currentVideoId READ currentVideoId NOTIFY playbackChanged)
    Q_PROPERTY(QString currentTitle READ currentTitle NOTIFY playbackChanged)
    Q_PROPERTY(QString currentChannel READ currentChannel NOTIFY playbackChanged)
    Q_PROPERTY(QString currentThumb READ currentThumb NOTIFY playbackChanged)
    Q_PROPERTY(QString videoFrameUrl READ videoFrameUrl NOTIFY videoFrameChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playbackChanged)
    Q_PROPERTY(bool paused READ paused NOTIFY playbackChanged)
    Q_PROPERTY(int positionSec READ positionSec NOTIFY progressChanged)
    Q_PROPERTY(int durationSec READ durationSec NOTIFY progressChanged)
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY authChanged)
    Q_PROPERTY(bool authRequired READ authRequired NOTIFY authChanged)
    Q_PROPERTY(bool authInProgress READ authInProgress NOTIFY authChanged)
    Q_PROPERTY(bool hasOAuthCredentials READ hasOAuthCredentials NOTIFY authChanged)
    Q_PROPERTY(QString authStatus READ authStatus NOTIFY authChanged)
    Q_PROPERTY(QString authUserCode READ authUserCode NOTIFY authChanged)
    Q_PROPERTY(QString authVerificationUrl READ authVerificationUrl NOTIFY authChanged)
    Q_PROPERTY(QString qrImageUrl READ qrImageUrl NOTIFY authChanged)
    Q_PROPERTY(int repaintTick READ repaintTick NOTIFY repaintTickChanged)

public:
    explicit YouTubeBackend(QObject *parent = nullptr);
    ~YouTubeBackend() override;

    QVariantList items() const { return m_items; }
    QString status() const { return m_status; }
    bool busy() const { return m_busy; }
    QString currentVideoId() const { return m_currentVideoId; }
    QString currentTitle() const { return m_currentTitle; }
    QString currentChannel() const { return m_currentChannel; }
    QString currentThumb() const { return m_currentThumb; }
    QString videoFrameUrl() const;
    QImage videoFrame() const { return m_videoFrame; }
    bool playing() const { return m_playing; }
    bool paused() const { return m_paused; }
    int positionSec() const { return m_positionSec; }
    int durationSec() const { return m_durationSec; }
    bool signedIn() const { return !m_accessToken.isEmpty() || !m_refreshToken.isEmpty(); }
    bool authRequired() const { return m_authRequired; }
    bool authInProgress() const { return m_authInProgress; }
    bool hasOAuthCredentials() const { return !m_clientId.isEmpty() && !m_clientSecret.isEmpty(); }
    QString authStatus() const { return m_authStatus; }
    QString authUserCode() const { return m_authUserCode; }
    QString authVerificationUrl() const { return m_authVerificationUrl; }
    QString qrImageUrl() const;
    QImage qrImage() const { return m_qrImage; }

    Q_INVOKABLE void loadTrending();
    Q_INVOKABLE void search(const QString &query);
    Q_INVOKABLE void playIndex(int index);
    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void stopPlayback();
    Q_INVOKABLE void nextTrack();
    Q_INVOKABLE void prevTrack();
    Q_INVOKABLE void startQrLogin();
    Q_INVOKABLE void cancelQrLogin();
    Q_INVOKABLE void signOut();
    Q_INVOKABLE void reloadAuthConfig();
    Q_INVOKABLE void setStatusBarVisible(bool visible);
    int repaintTick() const { return m_repaintTick; }
    void notifySurfaceShown();

signals:
    void itemsChanged();
    void statusChanged();
    void playbackChanged();
    void videoFrameChanged();
    void progressChanged();
    void authChanged();
    void repaintTickChanged();
    void playbackError(const QString &message);

private:
    struct VideoItem {
        QString videoId;
        QString title;
        QString channel;
        QString durationText;
        int durationSec = 0;
        QString thumbPath;
    };
    enum StreamFormat { HlsTs, AdaptiveMp4, ProgressiveMp4 };

    void fetchInnerTubeFeed(const QUrl &url, const QJsonObject &body, const QString &busyText, bool isSearch);
    void parseInnerTubeFeed(const QByteArray &jsonData, bool isSearch);
    void rebuildItems();
    void enqueueThumbnails();
    void pumpThumbQueue();
    void requestPlayer(const QString &videoId, const QString &visitorData, quint64 token, int attempt);
    bool handleStreamingData(const QJsonObject &streamingData, const QByteArray &userAgent, quint64 token, bool hlsOnly = false);
    void fetchHlsMaster(const QUrl &manifestUrl, quint64 token);
    void fetchHlsMediaPlaylists(const QUrl &videoPlaylistUrl, const QUrl &audioPlaylistUrl, quint64 token);
    void tryStartPendingHls(quint64 token);
    void startPlayback(const QList<QUrl> &videoSegments, const QList<QUrl> &audioSegments,
                       StreamFormat format = HlsTs, const QByteArray &userAgent = QByteArray());
    void readVideoFrames();
    void acquireAudioFocus();
    void releaseAudioFocus();
    void setStatus(const QString &text, bool busy);
    void notifyPlaybackError(const QString &message);
    void loadAuthState();
    void saveAuthState();
    void pollDeviceToken();
    void refreshAccessToken();

    QList<VideoItem> m_videos;
    QVariantList m_items;
    QString m_status;
    bool m_busy = false;

    int m_currentIndex = -1;
    QString m_currentVideoId;
    QString m_currentTitle;
    QString m_currentChannel;
    QString m_currentThumb;
    QImage m_videoFrame;
    QByteArray m_frameBytes;
    QByteArray m_gstStderr;
    unsigned int m_frameNumber = 0;
    bool m_playing = false;
    bool m_paused = false;
    bool m_audioOutput = false;
    bool m_hwAvailable = false;
    bool m_useHwThisTrack = false;
    bool m_hwFallbackTried = false;
    int m_videoWidth = 320;
    int m_videoHeight = 180;
    int m_frameBytesPerFrame = 320 * 180 * 4;
    int m_positionSec = 0;
    int m_durationSec = 0;
    bool m_userStopped = false;
    quint64 m_playToken = 0;
    QString m_visitorData;
    int m_pendingVideoFps = 24;
    QList<QUrl> m_currentVideoSegments;
    QList<QUrl> m_currentAudioSegments;
    StreamFormat m_currentStreamFormat = HlsTs;
    QByteArray m_currentStreamUserAgent;

    QNetworkAccessManager m_network;
    YouTubeMediaInput m_videoInput{m_network};
    YouTubeMediaInput m_audioInput{m_network};
    QTcpServer m_frameServer;
    QTcpSocket *m_frameSocket = nullptr;
    QNetworkReply *m_feedReply = nullptr;
    QNetworkReply *m_streamReply = nullptr;
    QNetworkReply *m_auxStreamReply = nullptr;
    QList<QUrl> m_pendingVideoSegments;
    QList<QUrl> m_pendingAudioSegments;
    bool m_pendingVideoDone = false;
    bool m_pendingAudioDone = false;
    YouTubeGstProcess m_gstProcess;
    QTimer m_progressTimer;

    QQueue<QString> m_thumbQueue;
    QSet<QString> m_thumbPending;
    int m_activeThumbJobs = 0;
    quint16 m_audioConnId = 0;

    QString m_clientId;
    QString m_clientSecret;
    QString m_accessToken;
    QString m_refreshToken;
    qint64 m_tokenExpiresAt = 0;
    QString m_deviceCode;
    QString m_authUserCode;
    QString m_authVerificationUrl;
    QString m_authStatus;
    bool m_authRequired = false;
    bool m_authInProgress = false;
    int m_pollIntervalSec = 5;
    unsigned int m_qrSeq = 0;
    QImage m_qrImage;
    QTimer m_authPollTimer;
    QNetworkReply *m_authReply = nullptr;
    int m_repaintTick = 0;
};
