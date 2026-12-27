#include "YouTubeBackend.h"
#include "HomebrewStorage.hpp"
#include "QrCodeGen.h"
#include "YouTubeTls.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QImageReader>
#include <QMetaEnum>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSslError>
#include <QUrl>
#include <QUrlQuery>
#include <QVariantMap>
#include <fcntl.h>
#include <signal.h>
#include <syslog.h>
#include <unistd.h>

namespace {

const QString kThumbDir = QStringLiteral("/tmp/medianav-yt/thumbs");
const QString kVisitorIdUrl = QStringLiteral("https://www.youtube.com/youtubei/v1/visitor_id?prettyPrint=false");
const QString kInnerTubeUrl = QStringLiteral("https://www.youtube.com/youtubei/v1/player?prettyPrint=false");
const QString kInnerTubeSearchUrl = QStringLiteral("https://www.youtube.com/youtubei/v1/search?prettyPrint=false");
const QString kWebUserAgent = QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/151.0.0.0 Safari/537.36");
const QString kVisionOsUserAgent = QStringLiteral("Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15");
constexpr int kVideoWidth = 320;
constexpr int kVideoHeight = 180;
constexpr int kFrameBytes = kVideoWidth * kVideoHeight * 4;

void blankFb1()
{
    QFile fb1Blank(QStringLiteral("/sys/class/graphics/fb1/blank"));
    if (fb1Blank.open(QIODevice::WriteOnly)) {
        fb1Blank.write("1\n");
        fb1Blank.close();
    }
}

void unblankFb1()
{
    QFile fb1Unblank(QStringLiteral("/sys/class/graphics/fb1/blank"));
    if (fb1Unblank.open(QIODevice::WriteOnly)) {
        fb1Unblank.write("0\n");
        fb1Unblank.close();
    }
}

int parseDurationText(const QString &text)
{
    const QString clean = text.trimmed();
    if (clean.isEmpty())
        return 0;
    const QStringList parts = clean.split(QLatin1Char(':'));
    if (parts.size() < 2 || parts.size() > 3)
        return 0;
    int total = 0;
    for (const QString &part : parts) {
        bool ok = false;
        const int v = part.toInt(&ok);
        if (!ok || v < 0)
            return 0;
        total = total * 60 + v;
    }
    return total;
}

void collectVideoRenderers(const QJsonValue &val, QList<QJsonObject> &out)
{
    if (out.size() >= 40)
        return;
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        const QJsonValue vr = obj.value(QStringLiteral("videoRenderer"));
        if (vr.isObject()) {
            const QJsonObject vrObj = vr.toObject();
            if (!vrObj.value(QStringLiteral("videoId")).toString().isEmpty())
                out.append(vrObj);
        }
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (out.size() >= 40)
                return;
            if (it.key() != QStringLiteral("videoRenderer"))
                collectVideoRenderers(it.value(), out);
        }
    } else if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (const QJsonValue &item : arr) {
            if (out.size() >= 40)
                return;
            collectVideoRenderers(item, out);
        }
    }
}

QString extractRunsOrSimple(const QJsonObject &obj)
{
    const QString simple = obj.value(QStringLiteral("simpleText")).toString().trimmed();
    if (!simple.isEmpty())
        return simple;
    const QJsonArray runs = obj.value(QStringLiteral("runs")).toArray();
    if (!runs.isEmpty())
        return runs.at(0).toObject().value(QStringLiteral("text")).toString().trimmed();
    return {};
}

QList<QUrl> buildRangeChunks(const QUrl &baseUrl, qint64 contentLength)
{
    qint64 total = contentLength;
    if (total <= 0) {
        const QString clen = QUrlQuery(baseUrl).queryItemValue(QStringLiteral("clen"));
        bool ok = false;
        const qint64 parsed = clen.toLongLong(&ok);
        if (ok && parsed > 0)
            total = parsed;
    }
    if (total <= 0)
        return {baseUrl};

    constexpr qint64 kChunkBytes = 1048576; // 1 MB per HTTP 200 chunk
    const QString baseStr = baseUrl.toString(QUrl::FullyEncoded);
    const QString sep = baseStr.contains(QLatin1Char('?')) ? QStringLiteral("&") : QStringLiteral("?");

    QList<QUrl> out;
    for (qint64 start = 0; start < total; start += kChunkBytes) {
        const qint64 end = qMin(total - 1, start + kChunkBytes - 1);
        out.append(QUrl(QStringLiteral("%1%2range=%3-%4").arg(baseStr, sep).arg(start).arg(end)));
    }
    return out;
}

QJsonObject innerTubeWebContext()
{
    QJsonObject client;
    client.insert(QStringLiteral("clientName"), QStringLiteral("WEB"));
    client.insert(QStringLiteral("clientVersion"), QStringLiteral("2.20250501.00.00"));
    client.insert(QStringLiteral("hl"), QStringLiteral("es"));
    client.insert(QStringLiteral("gl"), QStringLiteral("CO"));
    QJsonObject ctx;
    ctx.insert(QStringLiteral("client"), client);
    return ctx;
}

void abortAfter(QNetworkReply *reply, int milliseconds)
{
    QTimer::singleShot(milliseconds, reply, [reply]() {
        if (!reply->isFinished()) {
            reply->setProperty("timedOut", true);
            reply->abort();
        }
    });
}

QString networkProblem(QNetworkReply *reply)
{
    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError error = reply->error();
    if (httpStatus >= 200 && httpStatus < 300 && error == QNetworkReply::NoError)
        return {};

    const bool timedOut = reply->property("timedOut").toBool();
    const char *errorName = QMetaEnum::fromType<QNetworkReply::NetworkError>().valueToKey(error);
    syslog(LOG_WARNING, "HTTPS %s: HTTP=%d Qt error=%d (%s)", qPrintable(reply->url().host()),
           httpStatus, static_cast<int>(error), timedOut ? "timeout" : (errorName ? errorName : "unknown"));
    if (timedOut)
        return QStringLiteral("Tiempo de espera agotado");
    if (error == QNetworkReply::SslHandshakeFailedError)
        return QStringLiteral("No se pudo verificar la conexión TLS");
    if (httpStatus >= 300)
        return QStringLiteral("Error HTTP %1").arg(httpStatus);
    return QStringLiteral("Error de red (%1)").arg(error);
}

QString findTool(const QString &name, const QString &fallback)
{
    static const char *const prefixes[] = {"/usr/bin/", "/bin/", "/usr/sbin/", "/sbin/"};
    for (const char *prefix : prefixes) {
        const QString candidate = QString::fromLatin1(prefix) + name;
        if (QFileInfo::exists(candidate))
            return candidate;
    }
    return fallback;
}

QString formatDuration(int seconds)
{
    if (seconds < 0)
        return QStringLiteral("LIVE");
    if (seconds == 0)
        return QStringLiteral("0:00");
    const int hrs = seconds / 3600;
    const int mins = (seconds % 3600) / 60;
    const int secs = seconds % 60;
    if (hrs > 0)
        return QStringLiteral("%1:%2:%3").arg(hrs).arg(mins, 2, 10, QLatin1Char('0')).arg(secs, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(mins).arg(secs, 2, 10, QLatin1Char('0'));
}

QString extractVideoId(const QString &urlField)
{
    const int vPos = urlField.indexOf(QStringLiteral("v="));
    if (vPos >= 0) {
        QString id = urlField.mid(vPos + 2);
        const int amp = id.indexOf(QLatin1Char('&'));
        if (amp >= 0)
            id = id.left(amp);
        return id.trimmed();
    }
    return {};
}

bool isValidVideoId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9_-]{6,20}$"));
    return pattern.match(id).hasMatch();
}

void ytLog(const QString &msg)
{
    QFile f(QStringLiteral("/tmp/yt-debug.log"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        f.write(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss ")).toUtf8());
        f.write(msg.toUtf8());
        f.write("\n");
    }
}

} // namespace

YouTubeBackend::YouTubeBackend(QObject *parent)
    : QObject(parent), m_status(QStringLiteral("Listo"))
{
    m_hwAvailable = QFileInfo::exists(QStringLiteral("/dev/mxc_vpu")) &&
                    QFileInfo::exists(QStringLiteral("/dev/galcore"));
    QDir().mkpath(kThumbDir);
    logYouTubeTlsErrors(m_network);
    const auto streamFailed = [this](const QString &reason) {
        stopPlayback();
        notifyPlaybackError(reason);
    };
    connect(&m_videoInput, &YouTubeMediaInput::failed, this, streamFailed);
    connect(&m_audioInput, &YouTubeMediaInput::failed, this, streamFailed);
    connect(&m_frameServer, &QTcpServer::newConnection, this, [this]() {
        QTcpSocket *sock = m_frameServer.nextPendingConnection();
        if (!sock)
            return;
        if (m_frameSocket) {
            disconnect(m_frameSocket, nullptr, this, nullptr);
            m_frameSocket->close();
            m_frameSocket->deleteLater();
        }
        m_frameSocket = sock;
        m_frameSocket->setParent(this);
        connect(m_frameSocket, &QTcpSocket::readyRead, this, &YouTubeBackend::readVideoFrames);
    });
    connect(&m_gstProcess, &QProcess::readyReadStandardOutput, this, [this]() {
        const QByteArray out = m_gstProcess.readAllStandardOutput();
        if (out.isEmpty())
            return;
        QFile logFile(QStringLiteral("/tmp/yt-gst.log"));
        if (logFile.open(QIODevice::WriteOnly | QIODevice::Append))
            logFile.write(out);
        if (m_useHwThisTrack && !m_playing && out.contains("Setting pipeline to PLAYING")) {
            m_playing = true;
            m_progressTimer.start();
            emit playbackChanged();
            setStatus(m_audioOutput
                          ? QStringLiteral("Reproduciendo · 480p HW")
                          : QStringLiteral("Video · Sin salida de audio"),
                      false);
            const quint64 tok = m_playToken;
            QTimer::singleShot(350, this, [this, tok]() {
                if (tok == m_playToken && m_useHwThisTrack && m_gstProcess.state() != QProcess::NotRunning)
                    unblankFb1();
            });
        }
    });
    connect(&m_gstProcess, &QProcess::readyReadStandardError, this, [this]() {
        const QByteArray err = m_gstProcess.readAllStandardError();
        if (err.isEmpty())
            return;
        if (m_gstStderr.size() < 4096)
            m_gstStderr.append(err.left(4096 - m_gstStderr.size()));
        QFile logFile(QStringLiteral("/tmp/yt-gst.log"));
        if (logFile.open(QIODevice::WriteOnly | QIODevice::Append))
            logFile.write(err);
        syslog(LOG_WARNING, "GStreamer: %s", err.trimmed().left(500).constData());
    });

    m_progressTimer.setInterval(1000);
    connect(&m_progressTimer, &QTimer::timeout, this, [this]() {
        if (m_playing && !m_paused) {
            ++m_positionSec;
            emit progressChanged();
        }
    });

    connect(&m_gstProcess, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
            this, [this](int exitCode, QProcess::ExitStatus exitStatus) {
        m_progressTimer.stop();
        m_videoInput.stop();
        m_audioInput.stop();
        if (m_frameSocket) {
            disconnect(m_frameSocket, nullptr, this, nullptr);
            m_frameSocket->close();
            m_frameSocket->deleteLater();
            m_frameSocket = nullptr;
        }
        m_frameServer.close();
        if (m_hwAvailable)
            blankFb1();
        const bool wasUserStopped = m_userStopped;
        const bool wasPlaying = m_playing;
        m_userStopped = false;
        m_playing = false;
        m_paused = false;
        emit playbackChanged();
        ytLog(QStringLiteral("gst finished exit=%1 status=%2 wasPlaying=%3 wasUserStopped=%4")
                  .arg(exitCode)
                  .arg(int(exitStatus))
                  .arg(wasPlaying)
                  .arg(wasUserStopped));

        if (!wasUserStopped && exitStatus == QProcess::NormalExit && exitCode == 0) {
            if (m_currentIndex >= 0 && m_currentIndex + 1 < m_videos.size()) {
                playIndex(m_currentIndex + 1);
                return;
            }
            setStatus(QStringLiteral("Reproducción finalizada"), false);
        } else if (!wasUserStopped) {
            if (!wasPlaying && m_useHwThisTrack && !m_hwFallbackTried &&
                !m_currentVideoSegments.isEmpty() &&
                (m_currentStreamFormat == ProgressiveMp4 || !m_currentAudioSegments.isEmpty())) {
                m_hwFallbackTried = true;
                m_useHwThisTrack = false;
                syslog(LOG_WARNING, "GStreamer HW pipeline failed (exit=%d), falling back to SW", exitCode);
                startPlayback(m_currentVideoSegments, m_currentAudioSegments,
                              m_currentStreamFormat, m_currentStreamUserAgent);
                return;
            }
            const QByteArray tail = m_gstProcess.readAllStandardError();
            if (!tail.isEmpty()) {
                if (m_gstStderr.size() < 4096)
                    m_gstStderr.append(tail.left(4096 - m_gstStderr.size()));
                QFile logFile(QStringLiteral("/tmp/yt-gst.log"));
                if (logFile.open(QIODevice::WriteOnly | QIODevice::Append))
                    logFile.write(tail);
            }
            const QString text = QString::fromUtf8(m_gstStderr).trimmed();
            QString summary;
            const QStringList errLines = text.split(QLatin1Char('\n'), QString::SkipEmptyParts);
            for (const QString &line : errLines) {
                if (line.contains(QStringLiteral("ERROR"), Qt::CaseInsensitive)) {
                    summary = line.trimmed();
                    break;
                }
            }
            if (summary.isEmpty() && !errLines.isEmpty())
                summary = errLines.first().trimmed();
            syslog(LOG_WARNING, "GStreamer playback exit=%d: %s", exitCode, qPrintable(text.left(1800)));
            notifyPlaybackError(summary.isEmpty()
                                    ? QStringLiteral("Error de reproducción (código %1)").arg(exitCode)
                                    : QStringLiteral("Error (%1): %2").arg(exitCode).arg(summary.left(90)));
        }
    });

    connect(&m_gstProcess, static_cast<void (QProcess::*)(QProcess::ProcessError)>(&QProcess::error),
            this, [this](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            m_progressTimer.stop();
            m_playing = false;
            m_paused = false;
            emit playbackChanged();
            notifyPlaybackError(QStringLiteral("Falta gst-launch-1.0"));
        }
    });

    m_authPollTimer.setSingleShot(false);
    connect(&m_authPollTimer, &QTimer::timeout, this, &YouTubeBackend::pollDeviceToken);
    loadAuthState();

    loadTrending();
}

YouTubeBackend::~YouTubeBackend()
{
    stopPlayback();
}

QString YouTubeBackend::videoFrameUrl() const
{
    if (m_videoFrame.isNull())
        return {};
    return QStringLiteral("image://youtube-video/%1").arg(m_frameNumber);
}

QString YouTubeBackend::qrImageUrl() const
{
    if (m_qrImage.isNull())
        return {};
    return QStringLiteral("image://youtube-qr/%1").arg(m_qrSeq);
}

void YouTubeBackend::loadTrending()
{
    QJsonObject body;
    body.insert(QStringLiteral("context"), innerTubeWebContext());
    body.insert(QStringLiteral("query"), QStringLiteral("musica tendencias colombia"));
    fetchInnerTubeFeed(QUrl(kInnerTubeSearchUrl), body,
                       QStringLiteral("Cargando tendencias…"), false);
}

void YouTubeBackend::search(const QString &query)
{
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty())
        return;
    QJsonObject cfg;
    cfg.insert(QStringLiteral("lastQuery"), trimmed);
    HomebrewStorage::saveJson(QStringLiteral("com.projectbavn.youtube"), cfg);
    QJsonObject body;
    body.insert(QStringLiteral("context"), innerTubeWebContext());
    body.insert(QStringLiteral("query"), trimmed);
    fetchInnerTubeFeed(QUrl(kInnerTubeSearchUrl), body,
                       QStringLiteral("Buscando \"%1\"…").arg(trimmed), true);
}

void YouTubeBackend::fetchInnerTubeFeed(const QUrl &url, const QJsonObject &body,
                                        const QString &busyText, bool isSearch)
{
    if (m_feedReply) {
        disconnect(m_feedReply, nullptr, this, nullptr);
        m_feedReply->abort();
        m_feedReply->deleteLater();
    }

    setStatus(busyText, true);
    QNetworkRequest req = youtubeHttpsRequest(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("User-Agent", kWebUserAgent.toLatin1());
    QNetworkReply *reply = m_network.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_feedReply = reply;
    abortAfter(reply, 12000);
    connect(reply, &QNetworkReply::finished, this, [this, reply, isSearch]() {
        m_feedReply = nullptr;
        reply->deleteLater();
        const QString problem = networkProblem(reply);
        if (!problem.isEmpty()) {
            setStatus(problem, false);
            return;
        }
        parseInnerTubeFeed(reply->readAll(), isSearch);
    });
}

void YouTubeBackend::parseInnerTubeFeed(const QByteArray &jsonData, bool isSearch)
{
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonData, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        syslog(LOG_WARNING, "InnerTube feed: invalid JSON at offset %d: %s",
               error.offset, qPrintable(error.errorString()));
        setStatus(QStringLiteral("No se pudo cargar el contenido"), false);
        return;
    }

    QList<QJsonObject> renderers;
    collectVideoRenderers(doc.object(), renderers);

    QSet<QString> seen;
    QList<VideoItem> parsed;
    for (const QJsonObject &vr : renderers) {
        const QString vid = vr.value(QStringLiteral("videoId")).toString().trimmed();
        if (!isValidVideoId(vid) || seen.contains(vid))
            continue;
        seen.insert(vid);

        VideoItem item;
        item.videoId = vid;
        item.title = extractRunsOrSimple(vr.value(QStringLiteral("title")).toObject());
        item.channel = extractRunsOrSimple(vr.value(QStringLiteral("ownerText")).toObject());
        if (item.channel.isEmpty())
            item.channel = extractRunsOrSimple(vr.value(QStringLiteral("longBylineText")).toObject());

        item.durationText = extractRunsOrSimple(vr.value(QStringLiteral("lengthText")).toObject());
        item.durationSec = parseDurationText(item.durationText);
        if (item.durationSec <= 0)
            continue;
        if (!isSearch && item.durationSec > 2400)
            continue;
        item.durationText = formatDuration(item.durationSec);
        const QString localThumb = kThumbDir + QLatin1Char('/') + vid + QStringLiteral(".jpg");
        if (QImageReader(localThumb).canRead())
            item.thumbPath = QUrl::fromLocalFile(localThumb).toString();
        parsed.append(item);
        if (parsed.size() >= 25)
            break;
    }

    if (!isSearch && parsed.size() < 6) {
        search(QStringLiteral("musica tendencias"));
        return;
    }

    m_videos = parsed;
    m_currentIndex = -1;
    rebuildItems();
    enqueueThumbnails();
    syslog(LOG_INFO, "InnerTube %s: %d videos", isSearch ? "search" : "trending", m_videos.size());
    setStatus(m_videos.isEmpty() ? QStringLiteral("Sin resultados")
                                 : QStringLiteral("%1 videos").arg(m_videos.size()), false);
}

void YouTubeBackend::rebuildItems()
{
    m_items.clear();
    for (const VideoItem &v : m_videos) {
        QVariantMap map;
        map.insert(QStringLiteral("videoId"), v.videoId);
        map.insert(QStringLiteral("title"), v.title);
        map.insert(QStringLiteral("channel"), v.channel);
        map.insert(QStringLiteral("durationText"), v.durationText);
        map.insert(QStringLiteral("durationSec"), v.durationSec);
        map.insert(QStringLiteral("thumbPath"), v.thumbPath);
        m_items.append(map);
    }
    emit itemsChanged();
}

void YouTubeBackend::enqueueThumbnails()
{
    for (const VideoItem &v : m_videos) {
        if (!v.thumbPath.isEmpty() || m_thumbPending.contains(v.videoId))
            continue;
        m_thumbPending.insert(v.videoId);
        m_thumbQueue.enqueue(v.videoId);
    }
    pumpThumbQueue();
}

void YouTubeBackend::pumpThumbQueue()
{
    while (m_activeThumbJobs < 4 && !m_thumbQueue.isEmpty()) {
        const QString vid = m_thumbQueue.dequeue();
        const QString outPath = kThumbDir + QLatin1Char('/') + vid + QStringLiteral(".jpg");
        const QString thumbUrl = QStringLiteral("https://i.ytimg.com/vi/%1/mqdefault.jpg").arg(vid);

        ++m_activeThumbJobs;
        QNetworkReply *reply = m_network.get(youtubeHttpsRequest(QUrl(thumbUrl)));
        abortAfter(reply, 15000);
        connect(reply, &QNetworkReply::finished, this, [this, reply, vid, outPath]() {
            reply->deleteLater();
            --m_activeThumbJobs;
            m_thumbPending.remove(vid);

            const QString error = networkProblem(reply);
            const QByteArray image = reply->readAll();
            QSaveFile file(outPath);
            if (error.isEmpty() && image.startsWith("\xff\xd8") &&
                file.open(QIODevice::WriteOnly) && file.write(image) == image.size() && file.commit()) {
                const QString fileUrl = QUrl::fromLocalFile(outPath).toString();
                bool changed = false;
                for (int i = 0; i < m_videos.size(); ++i) {
                    if (m_videos[i].videoId == vid) {
                        m_videos[i].thumbPath = fileUrl;
                        changed = true;
                    }
                }
                if (m_currentVideoId == vid) {
                    m_currentThumb = fileUrl;
                    emit playbackChanged();
                }
                if (changed)
                    rebuildItems();
            }
            pumpThumbQueue();
        });
    }
}

void YouTubeBackend::playIndex(int index)
{
    if (index < 0 || index >= m_videos.size())
        return;

    stopPlayback();
    const quint64 token = ++m_playToken;
    m_useHwThisTrack = m_hwAvailable;
    m_hwFallbackTried = false;

    const VideoItem item = m_videos.at(index);
    m_currentIndex = index;
    m_currentVideoId = item.videoId;
    m_currentTitle = item.title;
    m_currentChannel = item.channel;
    m_currentThumb = item.thumbPath;
    m_durationSec = item.durationSec > 0 ? item.durationSec : 0;
    m_positionSec = 0;
    emit playbackChanged();
    emit progressChanged();

    setStatus(QStringLiteral("Obteniendo stream…"), true);
    ytLog(QStringLiteral("playIndex %1 id=%2 hw=%3").arg(index).arg(item.videoId).arg(m_hwAvailable));

    QNetworkRequest embedReq = youtubeHttpsRequest(
        QUrl(QStringLiteral("https://www.youtube.com/embed/%1").arg(item.videoId)));
    embedReq.setRawHeader("User-Agent", kWebUserAgent.toLatin1());
    embedReq.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    embedReq.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    QNetworkReply *reply = m_network.get(embedReq);
    m_streamReply = reply;
    abortAfter(reply, 12000);
    const QString videoId = item.videoId;
    connect(reply, &QNetworkReply::finished, this, [this, reply, videoId, token]() {
        if (m_streamReply == reply)
            m_streamReply = nullptr;
        reply->deleteLater();
        if (token != m_playToken)
            return;

        const QString problem = networkProblem(reply);
        if (!problem.isEmpty()) {
            ytLog(QStringLiteral("embed fail id=%1 err=%2").arg(videoId, problem));
            notifyPlaybackError(problem);
            return;
        }

        const QString html = QString::fromUtf8(reply->readAll());
        static const QRegularExpression vdRe(QStringLiteral("\"VISITOR_DATA\":\"([^\"]+)\""));
        const QRegularExpressionMatch match = vdRe.match(html);
        const QString visitorData = match.hasMatch() ? match.captured(1) : QString();
        ytLog(QStringLiteral("embed ok id=%1 vdLen=%2").arg(videoId).arg(visitorData.size()));
        if (visitorData.isEmpty()) {
            notifyPlaybackError(QStringLiteral("No se pudo iniciar sesión de video"));
            return;
        }
        m_visitorData = visitorData;
        requestPlayer(videoId, visitorData, token, 0);
    });
}

void YouTubeBackend::requestPlayer(const QString &videoId, const QString &visitorData, quint64 token, int attempt)
{
    if (token != m_playToken)
        return;

    QJsonObject clientObj;
    QByteArray reqUa;
    QByteArray clientIdHeader;
    QByteArray clientVerHeader;
    bool sendVisitor = false;
    bool sendOrigin = false;

    if (attempt == 0) {
        if (!m_refreshToken.isEmpty() && hasOAuthCredentials()) {
            const qint64 nowSec = QDateTime::currentMSecsSinceEpoch() / 1000;
            if (m_accessToken.isEmpty() || (m_tokenExpiresAt > 0 && nowSec >= m_tokenExpiresAt - 120))
                refreshAccessToken();
        }
        clientObj.insert(QStringLiteral("clientName"), QStringLiteral("VISIONOS"));
        clientObj.insert(QStringLiteral("clientVersion"), QStringLiteral("1.02"));
        clientObj.insert(QStringLiteral("deviceMake"), QStringLiteral("Apple"));
        clientObj.insert(QStringLiteral("deviceModel"), QStringLiteral("RealityDevice17,1"));
        clientObj.insert(QStringLiteral("userAgent"), kVisionOsUserAgent);
        clientObj.insert(QStringLiteral("osName"), QStringLiteral("visionOS"));
        clientObj.insert(QStringLiteral("osVersion"), QStringLiteral("26.5.23O471"));
        reqUa = kVisionOsUserAgent.toLatin1();
        clientIdHeader = "101";
        clientVerHeader = "1.02";
        sendVisitor = true;
        sendOrigin = true;
    } else if (attempt == 1) {
        clientObj.insert(QStringLiteral("clientName"), QStringLiteral("IOS"));
        clientObj.insert(QStringLiteral("clientVersion"), QStringLiteral("20.10.4"));
        clientObj.insert(QStringLiteral("deviceMake"), QStringLiteral("Apple"));
        clientObj.insert(QStringLiteral("deviceModel"), QStringLiteral("iPhone16,2"));
        clientObj.insert(QStringLiteral("osName"), QStringLiteral("iPhone"));
        clientObj.insert(QStringLiteral("osVersion"), QStringLiteral("18.3.2.22D82"));
        reqUa = QByteArrayLiteral("com.google.ios.youtube/20.10.4 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)");
        clientIdHeader = "5";
        clientVerHeader = "20.10.4";
    } else {
        clientObj.insert(QStringLiteral("clientName"), QStringLiteral("TVHTML5"));
        clientObj.insert(QStringLiteral("clientVersion"), QStringLiteral("7.20250501.12.00"));
        reqUa = QByteArrayLiteral("Mozilla/5.0 (ChromiumStylePlatform) Cobalt/Version");
        clientIdHeader = "7";
        clientVerHeader = "7.20250501.12.00";
        sendVisitor = true;
        sendOrigin = true;
    }

    clientObj.insert(QStringLiteral("hl"), QStringLiteral("en"));
    clientObj.insert(QStringLiteral("timeZone"), QStringLiteral("UTC"));
    clientObj.insert(QStringLiteral("utcOffsetMinutes"), 0);

    QJsonObject contextObj;
    contextObj.insert(QStringLiteral("client"), clientObj);

    QJsonObject bodyObj;
    bodyObj.insert(QStringLiteral("context"), contextObj);
    bodyObj.insert(QStringLiteral("videoId"), videoId);
    bodyObj.insert(QStringLiteral("contentCheckOk"), true);
    bodyObj.insert(QStringLiteral("racyCheckOk"), true);
    const QByteArray payload = QJsonDocument(bodyObj).toJson(QJsonDocument::Compact);

    QNetworkRequest request = youtubeHttpsRequest(QUrl(kInnerTubeUrl));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setRawHeader("User-Agent", reqUa);
    request.setRawHeader("X-Youtube-Client-Name", clientIdHeader);
    request.setRawHeader("X-Youtube-Client-Version", clientVerHeader);
    if (sendOrigin)
        request.setRawHeader("Origin", "https://www.youtube.com");
    if (sendVisitor && !visitorData.isEmpty())
        request.setRawHeader("X-Goog-Visitor-Id", visitorData.toUtf8());
    if (attempt == 2 && !m_accessToken.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());

    const int maxAttempt = m_accessToken.isEmpty() ? 1 : 2;

    QNetworkReply *reply = m_network.post(request, payload);
    m_streamReply = reply;
    abortAfter(reply, 12000);
    connect(reply, &QNetworkReply::finished, this, [this, reply, videoId, visitorData, token, attempt, maxAttempt, reqUa]() {
        if (m_streamReply == reply)
            m_streamReply = nullptr;
        reply->deleteLater();
        if (token != m_playToken)
            return;

        const QString problem = networkProblem(reply);
        if (!problem.isEmpty()) {
            if (attempt < maxAttempt) {
                requestPlayer(videoId, visitorData, token, attempt + 1);
                return;
            }
            notifyPlaybackError(problem);
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        const QJsonObject rootObj = doc.object();
        const QJsonObject playability = rootObj.value(QStringLiteral("playabilityStatus")).toObject();
        const QString playStatus = playability.value(QStringLiteral("status")).toString();
        const QJsonObject sd = rootObj.value(QStringLiteral("streamingData")).toObject();
        ytLog(QStringLiteral("player attempt=%1 status=%2 hls=%3 adap=%4 fmt=%5")
                  .arg(attempt)
                  .arg(playStatus)
                  .arg(!sd.value(QStringLiteral("hlsManifestUrl")).toString().isEmpty())
                  .arg(sd.value(QStringLiteral("adaptiveFormats")).toArray().size())
                  .arg(sd.value(QStringLiteral("formats")).toArray().size()));
        if (playStatus != QStringLiteral("OK")) {
            const QString reason = playability.value(QStringLiteral("reason")).toString(QStringLiteral("No disponible"));
            if (attempt < maxAttempt) {
                requestPlayer(videoId, visitorData, token, attempt + 1);
                return;
            }
            if (playStatus == QStringLiteral("LOGIN_REQUIRED") ||
                reason.contains(QStringLiteral("Sign in"), Qt::CaseInsensitive) ||
                reason.contains(QStringLiteral("bot"), Qt::CaseInsensitive)) {
                m_visitorData.clear();
                m_authRequired = true;
                emit authChanged();
                notifyPlaybackError(QStringLiteral("YouTube bloqueó la reproducción desde esta red"));
            } else {
                notifyPlaybackError(reason);
            }
            return;
        }

        const bool hlsOnly = (attempt == 0 || attempt == 1);
        if (!handleStreamingData(rootObj.value(QStringLiteral("streamingData")).toObject(), reqUa, token, hlsOnly)) {
            if (attempt < maxAttempt) {
                requestPlayer(videoId, visitorData, token, attempt + 1);
                return;
            }
            notifyPlaybackError(QStringLiteral("Sin stream compatible disponible"));
        }
    });
}

bool YouTubeBackend::handleStreamingData(const QJsonObject &streamingData, const QByteArray &userAgent, quint64 token, bool hlsOnly)
{
    const QString hlsUrl = streamingData.value(QStringLiteral("hlsManifestUrl")).toString();
    if (!hlsUrl.isEmpty()) {
        fetchHlsMaster(QUrl(hlsUrl), token);
        return true;
    }
    if (hlsOnly)
        return false;

    QUrl bestVideoUrl;
    qint64 bestVideoLen = 0;
    int bestVideoScore = -1;
    int bestVideoBitrate = INT_MAX;
    QUrl bestAudioUrl;
    qint64 bestAudioLen = 0;
    int bestAudioBitrate = -1;
    bool bestAudioIs140 = false;

    const QJsonArray adaptiveFormats = streamingData.value(QStringLiteral("adaptiveFormats")).toArray();
    for (const QJsonValue &val : adaptiveFormats) {
        const QJsonObject obj = val.toObject();
        const QString urlStr = obj.value(QStringLiteral("url")).toString();
        const QString mime = obj.value(QStringLiteral("mimeType")).toString();
        if (urlStr.isEmpty())
            continue;
        const qint64 cLen = obj.value(QStringLiteral("contentLength")).toString().toLongLong();
        if (mime.contains(QStringLiteral("video/mp4")) && mime.contains(QStringLiteral("avc1"))) {
            const int w = obj.value(QStringLiteral("width")).toInt();
            const int h = obj.value(QStringLiteral("height")).toInt();
            const int fps = obj.value(QStringLiteral("fps")).toInt(30);
            const int br = obj.value(QStringLiteral("bitrate")).toInt(INT_MAX);
            if (w <= 0 || h <= 0 || w > 854 || h > 480)
                continue;
            const int score = (fps <= 30 ? 10000 : 0) + h;
            if (score > bestVideoScore || (score == bestVideoScore && br < bestVideoBitrate)) {
                bestVideoScore = score;
                bestVideoBitrate = br;
                bestVideoUrl = QUrl(urlStr);
                bestVideoLen = cLen;
            }
        } else if (mime.contains(QStringLiteral("audio/mp4")) && mime.contains(QStringLiteral("mp4a"))) {
            const int itag = obj.value(QStringLiteral("itag")).toInt();
            const int br = obj.value(QStringLiteral("bitrate")).toInt();
            const bool is140 = (itag == 140);
            if (is140 && !bestAudioIs140) {
                bestAudioIs140 = true;
                bestAudioBitrate = br;
                bestAudioUrl = QUrl(urlStr);
                bestAudioLen = cLen;
            } else if (is140 == bestAudioIs140 && br <= 160000 && br > bestAudioBitrate) {
                bestAudioBitrate = br;
                bestAudioUrl = QUrl(urlStr);
                bestAudioLen = cLen;
            }
        }
    }
    if (bestVideoUrl.isValid() && bestAudioUrl.isValid()) {
        startPlayback(buildRangeChunks(bestVideoUrl, bestVideoLen),
                      buildRangeChunks(bestAudioUrl, bestAudioLen),
                      AdaptiveMp4, userAgent);
        return true;
    }

    QUrl bestProgUrl;
    int bestProgHeight = -1;
    const QJsonArray formats = streamingData.value(QStringLiteral("formats")).toArray();
    for (const QJsonValue &val : formats) {
        const QJsonObject obj = val.toObject();
        const QString urlStr = obj.value(QStringLiteral("url")).toString();
        const QString mime = obj.value(QStringLiteral("mimeType")).toString();
        if (urlStr.isEmpty())
            continue;
        if (mime.contains(QStringLiteral("video/mp4")) &&
            mime.contains(QStringLiteral("avc1")) &&
            mime.contains(QStringLiteral("mp4a"))) {
            const int h = obj.value(QStringLiteral("height")).toInt();
            if (h <= 480 && h > bestProgHeight) {
                bestProgHeight = h;
                bestProgUrl = QUrl(urlStr);
            }
        }
    }
    if (bestProgUrl.isValid()) {
        startPlayback({bestProgUrl}, {}, ProgressiveMp4, userAgent);
        return true;
    }

    return false;
}

void YouTubeBackend::fetchHlsMaster(const QUrl &manifestUrl, quint64 token)
{
    QNetworkRequest req = youtubeHttpsRequest(manifestUrl);
    req.setRawHeader("User-Agent", kWebUserAgent.toLatin1());
    QNetworkReply *reply = m_network.get(req);
    m_streamReply = reply;
    abortAfter(reply, 12000);
    connect(reply, &QNetworkReply::finished, this, [this, reply, token]() {
        if (m_streamReply == reply)
            m_streamReply = nullptr;
        reply->deleteLater();
        if (token != m_playToken)
            return;

        const QString problem = networkProblem(reply);
        if (!problem.isEmpty()) {
            setStatus(problem, false);
            return;
        }

        const QString body = QString::fromUtf8(reply->readAll());
        const QStringList lines = body.split(QLatin1Char('\n'));

        QUrl audioUrl;
        bool audioDefaultPicked = false;
        QUrl videoUrl;
        int bestVideoScore = -1;
        int bestVideoBandwidth = INT_MAX;
        int bestVideoFps = 24;

        static const QRegularExpression uriRe(QStringLiteral("URI=\"([^\"]+)\""));
        static const QRegularExpression fpsRe(QStringLiteral("FRAME-RATE=(\\d+)"));
        static const QRegularExpression resRe(QStringLiteral("RESOLUTION=(\\d+)x(\\d+)"));
        static const QRegularExpression bwRe(QStringLiteral("BANDWIDTH=(\\d+)"));
        for (int i = 0; i < lines.size(); ++i) {
            const QString line = lines.at(i).trimmed();
            if (line.startsWith(QStringLiteral("#EXT-X-MEDIA:")) && line.contains(QStringLiteral("TYPE=AUDIO"))) {
                const QRegularExpressionMatch m = uriRe.match(line);
                if (m.hasMatch()) {
                    const bool isDefault = line.contains(QStringLiteral("DEFAULT=YES"));
                    if (!audioUrl.isValid() || (isDefault && !audioDefaultPicked)) {
                        audioUrl = QUrl(m.captured(1));
                        if (isDefault)
                            audioDefaultPicked = true;
                    }
                }
            } else if (line.startsWith(QStringLiteral("#EXT-X-STREAM-INF:")) && line.contains(QStringLiteral("avc1"))) {
                if (i + 1 < lines.size()) {
                    const QString nextLine = lines.at(i + 1).trimmed();
                    if (nextLine.startsWith(QStringLiteral("https://"))) {
                        const QRegularExpressionMatch rm = resRe.match(line);
                        const int w = rm.hasMatch() ? rm.captured(1).toInt() : 0;
                        const int h = rm.hasMatch() ? rm.captured(2).toInt() : 0;
                        const QRegularExpressionMatch bm = bwRe.match(line);
                        const int bw = bm.hasMatch() ? bm.captured(1).toInt() : INT_MAX;

                        int score = 1;
                        if (m_hwAvailable) {
                            if (w > 0 && h > 0 && w <= 854 && h <= 480)
                                score = 10000 + h * 10 + (w <= 854 ? 5 : 0);
                            else if (w > 0 && h > 0)
                                score = qMax(1, 5000 - h);
                        } else {
                            if (w > 0 && h > 0 && w <= 640 && h <= 360)
                                score = 10000 + (h <= 240 ? 2000 + h : h);
                            else if (w > 0 && h > 0)
                                score = qMax(1, 5000 - h);
                        }

                        if (score > bestVideoScore || (score == bestVideoScore && bw < bestVideoBandwidth)) {
                            bestVideoScore = score;
                            bestVideoBandwidth = bw;
                            videoUrl = QUrl(nextLine);
                            const QRegularExpressionMatch fm = fpsRe.match(line);
                            if (fm.hasMatch())
                                bestVideoFps = qBound(15, fm.captured(1).toInt(), 60);
                        }
                    }
                }
            }
        }
        m_pendingVideoFps = bestVideoFps;

        if (!audioUrl.isValid()) {
            notifyPlaybackError(QStringLiteral("Sin flujo de audio compatible"));
            return;
        }
        if (!videoUrl.isValid()) {
            notifyPlaybackError(QStringLiteral("Sin imagen H.264 compatible"));
            return;
        }
        fetchHlsMediaPlaylists(videoUrl, audioUrl, token);
    });
}

void YouTubeBackend::fetchHlsMediaPlaylists(const QUrl &videoPlaylistUrl, const QUrl &audioPlaylistUrl, quint64 token)
{
    m_pendingVideoSegments.clear();
    m_pendingAudioSegments.clear();
    m_pendingVideoDone = false;
    m_pendingAudioDone = false;

    const auto parseSegments = [](const QByteArray &data) {
        QList<QUrl> out;
        const QStringList lines = QString::fromUtf8(data).split(QLatin1Char('\n'));
        for (const QString &raw : lines) {
            const QString line = raw.trimmed();
            if (line.startsWith(QStringLiteral("https://")))
                out.append(QUrl(line));
        }
        return out;
    };

    QNetworkRequest vReq = youtubeHttpsRequest(videoPlaylistUrl);
    vReq.setRawHeader("User-Agent", kWebUserAgent.toLatin1());
    QNetworkReply *vReply = m_network.get(vReq);
    m_streamReply = vReply;
    abortAfter(vReply, 12000);
    connect(vReply, &QNetworkReply::finished, this, [this, vReply, token, parseSegments]() {
        if (m_streamReply == vReply)
            m_streamReply = nullptr;
        vReply->deleteLater();
        if (token != m_playToken)
            return;

        const QString problem = networkProblem(vReply);
        if (!problem.isEmpty()) {
            stopPlayback();
            notifyPlaybackError(problem);
            return;
        }
        m_pendingVideoSegments = parseSegments(vReply->readAll());
        m_pendingVideoDone = true;
        tryStartPendingHls(token);
    });

    QNetworkRequest aReq = youtubeHttpsRequest(audioPlaylistUrl);
    aReq.setRawHeader("User-Agent", kWebUserAgent.toLatin1());
    QNetworkReply *aReply = m_network.get(aReq);
    m_auxStreamReply = aReply;
    abortAfter(aReply, 12000);
    connect(aReply, &QNetworkReply::finished, this, [this, aReply, token, parseSegments]() {
        if (m_auxStreamReply == aReply)
            m_auxStreamReply = nullptr;
        aReply->deleteLater();
        if (token != m_playToken)
            return;

        const QString problem = networkProblem(aReply);
        if (!problem.isEmpty()) {
            stopPlayback();
            notifyPlaybackError(problem);
            return;
        }
        m_pendingAudioSegments = parseSegments(aReply->readAll());
        m_pendingAudioDone = true;
        tryStartPendingHls(token);
    });
}

void YouTubeBackend::tryStartPendingHls(quint64 token)
{
    if (token != m_playToken || !m_pendingVideoDone || !m_pendingAudioDone)
        return;
    if (m_pendingVideoSegments.isEmpty() || m_pendingAudioSegments.isEmpty()) {
        notifyPlaybackError(QStringLiteral("Playlist HLS vacía"));
        return;
    }
    const QList<QUrl> videoSegs = m_pendingVideoSegments;
    const QList<QUrl> audioSegs = m_pendingAudioSegments;
    m_pendingVideoSegments.clear();
    m_pendingAudioSegments.clear();
    startPlayback(videoSegs, audioSegs);
}

void YouTubeBackend::startPlayback(const QList<QUrl> &videoSegments, const QList<QUrl> &audioSegments,
                                   StreamFormat format, const QByteArray &userAgent)
{
    m_currentVideoSegments = videoSegments;
    m_currentAudioSegments = audioSegments;
    m_currentStreamFormat = format;
    m_currentStreamUserAgent = userAgent.isEmpty() ? kWebUserAgent.toLatin1() : userAgent;
    const YouTubeMediaInput::Mode videoMode =
        (format == HlsTs)
            ? (m_useHwThisTrack ? YouTubeMediaInput::RebaseTs : YouTubeMediaInput::DemuxTsVideo)
            : YouTubeMediaInput::Raw;
    const bool videoOk = m_videoInput.listen(videoSegments, m_currentStreamUserAgent, videoMode);
    bool audioOk = true;
    if (format == ProgressiveMp4) {
        m_audioInput.stop();
    } else {
        audioOk = m_audioInput.listen(
            audioSegments, m_currentStreamUserAgent,
            format == HlsTs ? YouTubeMediaInput::StripId3 : YouTubeMediaInput::Raw);
    }
    if (!videoOk || !audioOk) {
        m_videoInput.stop();
        m_audioInput.stop();
        notifyPlaybackError(QStringLiteral("No se pudo preparar el stream"));
        return;
    }
    if (m_frameSocket) {
        disconnect(m_frameSocket, nullptr, this, nullptr);
        m_frameSocket->close();
        m_frameSocket->deleteLater();
        m_frameSocket = nullptr;
    }
    m_frameServer.close();
    if (!m_useHwThisTrack && !m_frameServer.listen(QHostAddress::LocalHost, 0)) {
        m_videoInput.stop();
        m_audioInput.stop();
        notifyPlaybackError(QStringLiteral("No se pudo iniciar receptor de video"));
        return;
    }
    m_userStopped = false;
    m_paused = false;
    m_positionSec = 0;
    m_frameBytes.clear();
    m_gstStderr.clear();
    QFile::remove(QStringLiteral("/tmp/yt-gst.log"));
    emit playbackChanged();
    emit progressChanged();
    setStatus(QStringLiteral("Cargando video…"), true);
    m_audioOutput = !QDir(QStringLiteral("/dev/snd")).entryList({QStringLiteral("pcmC*D*p")}, QDir::System).isEmpty();

    m_videoWidth = 320;
    m_videoHeight = 176;
    m_frameBytesPerFrame = m_videoWidth * m_videoHeight * 2;

    QStringList gstArgs;
    if (format == ProgressiveMp4) {
        gstArgs << QStringLiteral("tcpclientsrc") << QStringLiteral("host=127.0.0.1") << QStringLiteral("port=%1").arg(m_videoInput.port())
                << QStringLiteral("!") << QStringLiteral("queue")
                << QStringLiteral("max-size-buffers=0") << QStringLiteral("max-size-time=0") << QStringLiteral("max-size-bytes=2097152")
                << QStringLiteral("!") << QStringLiteral("qtdemux") << QStringLiteral("name=d")
                << QStringLiteral("d.video_0");
    } else if (format == HlsTs && !m_useHwThisTrack) {
        gstArgs << QStringLiteral("tcpclientsrc") << QStringLiteral("host=127.0.0.1") << QStringLiteral("port=%1").arg(m_videoInput.port())
                << QStringLiteral("!") << QStringLiteral("typefind");
    } else {
        gstArgs << QStringLiteral("tcpclientsrc") << QStringLiteral("host=127.0.0.1") << QStringLiteral("port=%1").arg(m_videoInput.port())
                << QStringLiteral("!") << QStringLiteral("queue")
                << QStringLiteral("max-size-buffers=0") << QStringLiteral("max-size-time=0") << QStringLiteral("max-size-bytes=4194304");
        if (format == HlsTs) {
            gstArgs << QStringLiteral("!") << QStringLiteral("video/mpegts,systemstream=true,packetsize=188")
                    << QStringLiteral("!") << QStringLiteral("aiurdemux");
        } else {
            gstArgs << QStringLiteral("!") << QStringLiteral("qtdemux");
        }
    }
    if (m_useHwThisTrack) {
        gstArgs << QStringLiteral("!") << QStringLiteral("queue")
                << QStringLiteral("max-size-buffers=0") << QStringLiteral("max-size-bytes=0") << QStringLiteral("max-size-time=4000000000")
                << QStringLiteral("!") << QStringLiteral("h264parse")
                << QStringLiteral("!") << QStringLiteral("vpudec")
                << QStringLiteral("!") << QStringLiteral("imxv4l2sink")
                << QStringLiteral("overlay-left=0")
                << QStringLiteral("overlay-top=0")
                << QStringLiteral("overlay-width=800")
                << QStringLiteral("overlay-height=480")
                << QStringLiteral("alpha=255")
                << QStringLiteral("color-key=66051")
                << QStringLiteral("sync=true")
                << QStringLiteral("qos=true")
                << QStringLiteral("max-lateness=40000000");
    } else {
        gstArgs << QStringLiteral("!") << QStringLiteral("queue")
                << QStringLiteral("max-size-buffers=0") << QStringLiteral("max-size-time=0") << QStringLiteral("max-size-bytes=1048576")
                << QStringLiteral("!") << QStringLiteral("h264parse")
                << QStringLiteral("!") << QStringLiteral("avdec_h264")
                << QStringLiteral("!") << QStringLiteral("videorate") << QStringLiteral("max-rate=30")
                << QStringLiteral("!") << QStringLiteral("videoconvert")
                << QStringLiteral("!") << QStringLiteral("videoscale") << QStringLiteral("add-borders=true")
                << QStringLiteral("!") << QStringLiteral("video/x-raw,format=RGB16,width=%1,height=%2,pixel-aspect-ratio=1/1").arg(m_videoWidth).arg(m_videoHeight)
                << QStringLiteral("!") << QStringLiteral("queue") << QStringLiteral("leaky=downstream") << QStringLiteral("max-size-buffers=2")
                << QStringLiteral("!") << QStringLiteral("tcpclientsink")
                << QStringLiteral("host=127.0.0.1")
                << QStringLiteral("port=%1").arg(m_frameServer.serverPort())
                << QStringLiteral("sync=false") << QStringLiteral("async=false");
    }
    if (format == ProgressiveMp4) {
        gstArgs << QStringLiteral("d.audio_0")
                << QStringLiteral("!") << QStringLiteral("queue")
                << QStringLiteral("max-size-buffers=0") << QStringLiteral("max-size-bytes=0") << QStringLiteral("max-size-time=4000000000");
    } else if (format == AdaptiveMp4) {
        gstArgs << QStringLiteral("tcpclientsrc") << QStringLiteral("host=127.0.0.1") << QStringLiteral("port=%1").arg(m_audioInput.port())
                << QStringLiteral("!") << QStringLiteral("queue")
                << QStringLiteral("max-size-buffers=0") << QStringLiteral("max-size-bytes=0") << QStringLiteral("max-size-time=4000000000")
                << QStringLiteral("!") << QStringLiteral("qtdemux");
    } else {
        gstArgs << QStringLiteral("tcpclientsrc") << QStringLiteral("host=127.0.0.1") << QStringLiteral("port=%1").arg(m_audioInput.port())
                << QStringLiteral("!") << QStringLiteral("typefind")
                << QStringLiteral("!") << QStringLiteral("queue")
                << QStringLiteral("max-size-buffers=0") << QStringLiteral("max-size-bytes=0") << QStringLiteral("max-size-time=4000000000");
    }
    gstArgs << QStringLiteral("!") << QStringLiteral("aacparse")
            << QStringLiteral("!") << QStringLiteral("avdec_aac")
            << QStringLiteral("!") << QStringLiteral("audioconvert")
            << QStringLiteral("!") << QStringLiteral("audioresample")
            << QStringLiteral("!") << (m_audioOutput ? QStringLiteral("alsasink") : QStringLiteral("fakesink"))
            << QStringLiteral("sync=true");
    if (m_audioOutput)
        gstArgs << QStringLiteral("buffer-time=200000") << QStringLiteral("latency-time=20000");
    else
        gstArgs.append(QStringLiteral("async=false"));
    acquireAudioFocus();
    if (m_hwAvailable)
        blankFb1();
    m_gstProcess.start(
        findTool(QStringLiteral("gst-launch-1.0"), QStringLiteral("/usr/bin/gst-launch-1.0")),
        gstArgs);
    ytLog(QStringLiteral("gst start format=%1 hw=%2 audio=%3 pid=%4 vsegs=%5")
              .arg(int(format))
              .arg(m_useHwThisTrack)
              .arg(m_audioOutput)
              .arg(m_gstProcess.processId())
              .arg(videoSegments.size()));
}

void YouTubeBackend::acquireAudioFocus()
{
    if (!m_audioOutput || m_audioConnId != 0)
        return;
    const QString dbusSend = findTool(QStringLiteral("dbus-send"), QStringLiteral("/usr/bin/dbus-send"));
    QProcess proc;
    proc.start(
        dbusSend,
        QStringList()
            << QStringLiteral("--system")
            << QStringLiteral("--print-reply")
            << QStringLiteral("--dest=org.genivi.audiomanager")
            << QStringLiteral("/org/genivi/audiomanager/commandinterface")
            << QStringLiteral("org.genivi.audiomanager.commandinterface.Connect")
            << QStringLiteral("uint16:15")
            << QStringLiteral("uint16:1"));
    if (!proc.waitForFinished(800)) {
        proc.kill();
        return;
    }
    const QString out = QString::fromUtf8(proc.readAllStandardOutput());
    const QStringList lines = out.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(QStringLiteral("uint16 "))) {
            bool ok = false;
            const uint val = trimmed.mid(7).trimmed().toUInt(&ok);
            if (ok && val > 0 && val <= 0xFFFFu) {
                m_audioConnId = static_cast<quint16>(val);
                break;
            }
        }
    }
}

void YouTubeBackend::releaseAudioFocus()
{
    if (m_audioConnId == 0)
        return;
    const quint16 connId = m_audioConnId;
    m_audioConnId = 0;
    const QString dbusSend = findTool(QStringLiteral("dbus-send"), QStringLiteral("/usr/bin/dbus-send"));
    QProcess::startDetached(
        dbusSend,
        QStringList()
            << QStringLiteral("--system")
            << QStringLiteral("--dest=org.genivi.audiomanager")
            << QStringLiteral("/org/genivi/audiomanager/commandinterface")
            << QStringLiteral("org.genivi.audiomanager.commandinterface.Disconnect")
            << QStringLiteral("uint16:%1").arg(connId));
}

void YouTubeBackend::readVideoFrames()
{
    if (!m_frameSocket)
        return;
    m_frameBytes.append(m_frameSocket->readAll());
    const int frames = m_frameBytes.size() / m_frameBytesPerFrame;
    if (frames == 0)
        return;

    const auto *pixels = reinterpret_cast<const uchar *>(m_frameBytes.constData() + (frames - 1) * m_frameBytesPerFrame);
    m_videoFrame = QImage(pixels, m_videoWidth, m_videoHeight, QImage::Format_RGB16).copy();
    m_frameBytes.remove(0, frames * m_frameBytesPerFrame);
    ++m_frameNumber;
    emit videoFrameChanged();

    if (!m_playing) {
        m_playing = true;
        m_progressTimer.start();
        emit playbackChanged();
        setStatus(m_audioOutput
                      ? (m_useHwThisTrack ? QStringLiteral("Reproduciendo · 480p HW") : QStringLiteral("Reproduciendo"))
                      : QStringLiteral("Video · Sin salida de audio"),
                  false);
    }
}

void YouTubeBackend::togglePause()
{
    if (!m_playing || m_gstProcess.state() == QProcess::NotRunning)
        return;
    const qint64 pid = m_gstProcess.processId();
    if (pid <= 0)
        return;
    m_paused = !m_paused;
    ::kill(static_cast<pid_t>(pid), m_paused ? SIGSTOP : SIGCONT);
    emit playbackChanged();
    setStatus(m_paused ? QStringLiteral("En pausa") : QStringLiteral("Reproduciendo"), false);
}

void YouTubeBackend::stopPlayback()
{
    ++m_playToken;
    bool cancelledRequest = false;
    if (m_streamReply) {
        disconnect(m_streamReply, nullptr, this, nullptr);
        m_streamReply->abort();
        m_streamReply->deleteLater();
        m_streamReply = nullptr;
        cancelledRequest = true;
    }
    if (m_auxStreamReply) {
        disconnect(m_auxStreamReply, nullptr, this, nullptr);
        m_auxStreamReply->abort();
        m_auxStreamReply->deleteLater();
        m_auxStreamReply = nullptr;
        cancelledRequest = true;
    }
    m_pendingVideoSegments.clear();
    m_pendingAudioSegments.clear();
    m_pendingVideoDone = false;
    m_pendingAudioDone = false;
    if (cancelledRequest)
        setStatus(QStringLiteral("Reproducción detenida"), false);
    m_progressTimer.stop();
    releaseAudioFocus();
    if (m_gstProcess.state() != QProcess::NotRunning) {
        m_userStopped = true;
        const qint64 pid = m_gstProcess.processId();
        if (m_paused && pid > 0)
            ::kill(static_cast<pid_t>(pid), SIGCONT);
        m_gstProcess.terminate();
        if (!m_gstProcess.waitForFinished(400))
            m_gstProcess.kill();
    }
    m_videoInput.stop();
    m_audioInput.stop();
    if (m_frameSocket) {
        disconnect(m_frameSocket, nullptr, this, nullptr);
        m_frameSocket->close();
        m_frameSocket->deleteLater();
        m_frameSocket = nullptr;
    }
    m_frameServer.close();
    if (m_hwAvailable)
        blankFb1();
    m_frameBytes.clear();
    m_videoFrame = QImage();
    emit videoFrameChanged();
    m_playing = false;
    m_paused = false;
    m_positionSec = 0;
    emit playbackChanged();
    emit progressChanged();
}

void YouTubeBackend::nextTrack()
{
    if (m_videos.isEmpty())
        return;
    const int next = (m_currentIndex + 1 < m_videos.size()) ? (m_currentIndex + 1) : 0;
    playIndex(next);
}

void YouTubeBackend::prevTrack()
{
    if (m_videos.isEmpty())
        return;
    const int prev = (m_currentIndex > 0) ? (m_currentIndex - 1) : (m_videos.size() - 1);
    playIndex(prev);
}

void YouTubeBackend::setStatus(const QString &text, bool busy)
{
    m_status = text;
    m_busy = busy;
    emit statusChanged();
}

void YouTubeBackend::notifyPlaybackError(const QString &message)
{
    setStatus(message, false);

    QJsonObject toast;
    toast.insert(QStringLiteral("cmd"), QStringLiteral("toast"));
    toast.insert(QStringLiteral("title"), QStringLiteral("YouTube"));
    toast.insert(QStringLiteral("body"), message);
    toast.insert(QStringLiteral("type"), QStringLiteral("error"));
    const QByteArray payload = QJsonDocument(toast).toJson(QJsonDocument::Compact) + '\n';

    QTcpSocket *sock = new QTcpSocket(this);
    connect(sock, &QTcpSocket::connected, sock, [sock, payload]() {
        sock->write(payload);
        sock->flush();
        sock->disconnectFromHost();
    });
    connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
    connect(sock, static_cast<void (QAbstractSocket::*)(QAbstractSocket::SocketError)>(&QAbstractSocket::error),
            sock, &QObject::deleteLater);
    QTimer::singleShot(1500, sock, &QObject::deleteLater);
    sock->connectToHost(QHostAddress::LocalHost, 47100);

    emit playbackError(message);
}

void YouTubeBackend::setStatusBarVisible(bool visible)
{
    QJsonObject msg;
    msg.insert(QStringLiteral("cmd"), QStringLiteral("statusbar"));
    msg.insert(QStringLiteral("visible"), visible);
    const QByteArray payload = QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n';

    QTcpSocket *sock = new QTcpSocket(this);
    connect(sock, &QTcpSocket::connected, sock, [sock, payload]() {
        sock->write(payload);
        sock->flush();
        sock->disconnectFromHost();
    });
    connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
    connect(sock, static_cast<void (QAbstractSocket::*)(QAbstractSocket::SocketError)>(&QAbstractSocket::error),
            sock, &QObject::deleteLater);
    QTimer::singleShot(1200, sock, &QObject::deleteLater);
    sock->connectToHost(QHostAddress::LocalHost, 47101);
}

void YouTubeBackend::loadAuthState()
{
    QJsonObject saved = HomebrewStorage::loadJson(QStringLiteral("com.projectbavn.youtube.auth"));
    if (saved.isEmpty())
        saved = HomebrewStorage::loadJson(QStringLiteral("com.homebrew.youtube.auth"));
    m_clientId = saved.value(QStringLiteral("clientId")).toString().trimmed();
    m_clientSecret = saved.value(QStringLiteral("clientSecret")).toString().trimmed();
    m_accessToken = saved.value(QStringLiteral("accessToken")).toString().trimmed();
    m_refreshToken = saved.value(QStringLiteral("refreshToken")).toString().trimmed();
    m_tokenExpiresAt = static_cast<qint64>(saved.value(QStringLiteral("tokenExpiresAt")).toDouble(0));

    if (m_clientId.isEmpty() || m_clientSecret.isEmpty()) {
        QFile f(QStringLiteral("/app/bin/com.projectbavn.youtube/oauth.json"));
        if (!f.exists())
            f.setFileName(QStringLiteral("/app/bin/com.homebrew.youtube/oauth.json"));
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
            if (m_clientId.isEmpty())
                m_clientId = obj.value(QStringLiteral("clientId")).toString().trimmed();
            if (m_clientSecret.isEmpty())
                m_clientSecret = obj.value(QStringLiteral("clientSecret")).toString().trimmed();
        }
    }
#ifdef YT_DEFAULT_CLIENT_ID
    if (m_clientId.isEmpty())
        m_clientId = QStringLiteral(YT_DEFAULT_CLIENT_ID);
#endif
#ifdef YT_DEFAULT_CLIENT_SECRET
    if (m_clientSecret.isEmpty())
        m_clientSecret = QStringLiteral(YT_DEFAULT_CLIENT_SECRET);
#endif

    if (!m_refreshToken.isEmpty() && hasOAuthCredentials()) {
        const qint64 nowSec = QDateTime::currentMSecsSinceEpoch() / 1000;
        if (m_accessToken.isEmpty() || (m_tokenExpiresAt > 0 && nowSec >= m_tokenExpiresAt - 120)) {
            m_authStatus = QStringLiteral("Renovando sesión…");
            refreshAccessToken();
        } else {
            m_authStatus = QStringLiteral("Sesión activa");
        }
    } else if (!hasOAuthCredentials()) {
        m_authStatus = QStringLiteral("Inicio de sesión no disponible");
    } else {
        m_authStatus = QStringLiteral("Sin sesión iniciada");
    }
    emit authChanged();
}

void YouTubeBackend::saveAuthState()
{
    QJsonObject obj;
    if (!m_clientId.isEmpty())
        obj.insert(QStringLiteral("clientId"), m_clientId);
    if (!m_clientSecret.isEmpty())
        obj.insert(QStringLiteral("clientSecret"), m_clientSecret);
    if (!m_accessToken.isEmpty())
        obj.insert(QStringLiteral("accessToken"), m_accessToken);
    if (!m_refreshToken.isEmpty())
        obj.insert(QStringLiteral("refreshToken"), m_refreshToken);
    if (m_tokenExpiresAt > 0)
        obj.insert(QStringLiteral("tokenExpiresAt"), static_cast<double>(m_tokenExpiresAt));
    HomebrewStorage::saveJson(QStringLiteral("com.projectbavn.youtube.auth"), obj);
}

void YouTubeBackend::reloadAuthConfig()
{
    loadAuthState();
}

void YouTubeBackend::startQrLogin()
{
    cancelQrLogin();
    loadAuthState();

    if (!hasOAuthCredentials()) {
        m_authVerificationUrl.clear();
        m_authUserCode.clear();
        m_qrImage = QImage();
        ++m_qrSeq;
        m_authStatus = QStringLiteral("Inicio de sesión no disponible en esta versión");
        emit authChanged();
        return;
    }

    m_authInProgress = true;
    m_authUserCode.clear();
    m_authVerificationUrl.clear();
    m_authStatus = QStringLiteral("Solicitando código QR a Google…");
    emit authChanged();

    QUrlQuery params;
    params.addQueryItem(QStringLiteral("client_id"), m_clientId);
    params.addQueryItem(QStringLiteral("scope"), QStringLiteral("https://www.googleapis.com/auth/youtube"));

    QNetworkRequest req = youtubeHttpsRequest(QUrl(QStringLiteral("https://oauth2.googleapis.com/device/code")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));

    QNetworkReply *reply = m_network.post(req, params.toString(QUrl::FullyEncoded).toUtf8());
    m_authReply = reply;
    abortAfter(reply, 12000);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (m_authReply == reply)
            m_authReply = nullptr;
        reply->deleteLater();

        const QString problem = networkProblem(reply);
        if (!problem.isEmpty()) {
            m_authInProgress = false;
            m_authStatus = problem;
            emit authChanged();
            return;
        }

        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        m_deviceCode = obj.value(QStringLiteral("device_code")).toString();
        m_authUserCode = obj.value(QStringLiteral("user_code")).toString();
        m_authVerificationUrl = obj.value(QStringLiteral("verification_url")).toString();
        if (m_authVerificationUrl.isEmpty())
            m_authVerificationUrl = QStringLiteral("https://www.google.com/device");
        m_pollIntervalSec = qBound(3, obj.value(QStringLiteral("interval")).toInt(5), 30);

        if (m_deviceCode.isEmpty() || m_authUserCode.isEmpty()) {
            m_authInProgress = false;
            m_authStatus = obj.value(QStringLiteral("error_description")).toString(QStringLiteral("No se recibió código de Google"));
            emit authChanged();
            return;
        }

        QString qrUrl = m_authVerificationUrl;
        if (qrUrl.contains(QStringLiteral("google.com/device")) && !qrUrl.contains(QStringLiteral("user_code=")))
            qrUrl += (qrUrl.contains(QLatin1Char('?')) ? QStringLiteral("&") : QStringLiteral("?")) +
                     QStringLiteral("user_code=") + QString::fromLatin1(QUrl::toPercentEncoding(m_authUserCode));

        m_qrImage = QrCodeGen::encodeToImage(qrUrl, 6);
        ++m_qrSeq;
        m_authStatus = QStringLiteral("Escanea el QR e ingresa el código en tu teléfono");
        m_authPollTimer.start(m_pollIntervalSec * 1000);
        emit authChanged();
    });
}

void YouTubeBackend::cancelQrLogin()
{
    m_authPollTimer.stop();
    if (m_authReply) {
        disconnect(m_authReply, nullptr, this, nullptr);
        m_authReply->abort();
        m_authReply->deleteLater();
        m_authReply = nullptr;
    }
    m_deviceCode.clear();
    m_authInProgress = false;
    emit authChanged();
}

void YouTubeBackend::pollDeviceToken()
{
    if (!m_authInProgress || m_deviceCode.isEmpty() || m_authReply)
        return;

    QUrlQuery params;
    params.addQueryItem(QStringLiteral("client_id"), m_clientId);
    params.addQueryItem(QStringLiteral("client_secret"), m_clientSecret);
    params.addQueryItem(QStringLiteral("device_code"), m_deviceCode);
    params.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("urn:ietf:params:oauth:grant-type:device_code"));

    QNetworkRequest req = youtubeHttpsRequest(QUrl(QStringLiteral("https://oauth2.googleapis.com/token")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));

    QNetworkReply *reply = m_network.post(req, params.toString(QUrl::FullyEncoded).toUtf8());
    m_authReply = reply;
    abortAfter(reply, 10000);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (m_authReply == reply)
            m_authReply = nullptr;
        reply->deleteLater();

        const QByteArray raw = reply->readAll();
        const QJsonObject obj = QJsonDocument::fromJson(raw).object();
        const QString accessToken = obj.value(QStringLiteral("access_token")).toString();
        if (!accessToken.isEmpty()) {
            m_accessToken = accessToken;
            const QString rt = obj.value(QStringLiteral("refresh_token")).toString();
            if (!rt.isEmpty())
                m_refreshToken = rt;
            const qint64 expiresIn = obj.value(QStringLiteral("expires_in")).toInt(3600);
            m_tokenExpiresAt = (QDateTime::currentMSecsSinceEpoch() / 1000) + expiresIn;
            m_authPollTimer.stop();
            m_authInProgress = false;
            m_authRequired = false;
            m_deviceCode.clear();
            m_authUserCode.clear();
            m_qrImage = QImage();
            ++m_qrSeq;
            m_authStatus = QStringLiteral("Sesión guardada");
            saveAuthState();
            emit authChanged();
            setStatus(QStringLiteral("Sesión iniciada"), false);
            return;
        }

        const QString err = obj.value(QStringLiteral("error")).toString();
        if (err == QStringLiteral("authorization_pending"))
            return;
        if (err == QStringLiteral("slow_down")) {
            m_pollIntervalSec = qMin(30, m_pollIntervalSec + 5);
            m_authPollTimer.start(m_pollIntervalSec * 1000);
            return;
        }
        if (!err.isEmpty()) {
            m_authPollTimer.stop();
            m_authInProgress = false;
            m_deviceCode.clear();
            m_authStatus = obj.value(QStringLiteral("error_description")).toString(err);
            emit authChanged();
        }
    });
}

void YouTubeBackend::refreshAccessToken()
{
    if (m_refreshToken.isEmpty() || !hasOAuthCredentials())
        return;

    QUrlQuery params;
    params.addQueryItem(QStringLiteral("client_id"), m_clientId);
    params.addQueryItem(QStringLiteral("client_secret"), m_clientSecret);
    params.addQueryItem(QStringLiteral("refresh_token"), m_refreshToken);
    params.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));

    QNetworkRequest req = youtubeHttpsRequest(QUrl(QStringLiteral("https://oauth2.googleapis.com/token")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));

    QNetworkReply *reply = m_network.post(req, params.toString(QUrl::FullyEncoded).toUtf8());
    abortAfter(reply, 12000);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        const QString accessToken = obj.value(QStringLiteral("access_token")).toString();
        if (!accessToken.isEmpty()) {
            m_accessToken = accessToken;
            const qint64 expiresIn = obj.value(QStringLiteral("expires_in")).toInt(3600);
            m_tokenExpiresAt = (QDateTime::currentMSecsSinceEpoch() / 1000) + expiresIn;
            m_authRequired = false;
            m_authStatus = QStringLiteral("Sesión activa");
            saveAuthState();
            emit authChanged();
        } else {
            m_authStatus = obj.value(QStringLiteral("error_description")).toString(QStringLiteral("Sesión expirada; inicia con QR"));
            emit authChanged();
        }
    });
}

void YouTubeBackend::signOut()
{
    cancelQrLogin();
    m_accessToken.clear();
    m_refreshToken.clear();
    m_tokenExpiresAt = 0;
    m_authUserCode.clear();
    m_authVerificationUrl.clear();
    m_qrImage = QImage();
    ++m_qrSeq;
    m_authStatus = hasOAuthCredentials()
                       ? QStringLiteral("Sin sesión iniciada")
                       : QStringLiteral("Falta clientId/clientSecret OAuth TV en config.json");
    saveAuthState();
    emit authChanged();
}

void YouTubeBackend::notifySurfaceShown()
{
    ++m_repaintTick;
    emit repaintTickChanged();
    QTimer::singleShot(150, this, [this]() {
        ++m_repaintTick;
        emit repaintTickChanged();
    });
}
