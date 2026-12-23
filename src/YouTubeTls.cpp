#include <QtCore/qglobal.h>

// The SDK build headers disable SSL. The firmware QtNetwork exports these APIs.
#undef QT_NO_SSL

#include "YouTubeTls.h"

#include <QDebug>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <syslog.h>

namespace {

QList<QSslCertificate> authoritiesWith(const char *first, const char *second)
{
    auto certificates = QSslConfiguration::systemCaCertificates();
    const char *files[] = {first, second};
    for (const char *path : files) {
        QFile file(QString::fromLatin1(path));
        if (file.open(QIODevice::ReadOnly))
            certificates.append(QSslCertificate::fromData(file.readAll()));
    }
    return certificates;
}

} // namespace

QNetworkRequest youtubeHttpsRequest(const QUrl &url)
{
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);

    const QString host = url.host();
    const QList<QSslCertificate> *authorities = nullptr;
    if (host == QStringLiteral("api.piped.private.coffee")) {
        static const auto piped = authoritiesWith(":/certificates/isrg-root-x1.pem", ":/certificates/isrg-root-x2.pem");
        authorities = &piped;
    } else if (host == QStringLiteral("i.ytimg.com") || host == QStringLiteral("www.youtube.com") ||
               host == QStringLiteral("oauth2.googleapis.com") || host == QStringLiteral("www.googleapis.com") ||
               host.endsWith(QStringLiteral(".googlevideo.com"))) {
        static const auto google = authoritiesWith(":/certificates/gtsr1.pem", ":/certificates/gtsr4.pem");
        authorities = &google;
    }
    if (authorities) {
        QSslConfiguration tls = request.sslConfiguration();
        tls.setCaCertificates(*authorities);
        request.setSslConfiguration(tls);
    }

    return request;
}

void logYouTubeTlsErrors(QNetworkAccessManager &network)
{
    QObject::connect(&network, &QNetworkAccessManager::sslErrors, &network,
                     [](QNetworkReply *reply, const QList<QSslError> &errors) {
        const QString host = reply->url().host();
        for (const QSslError &error : errors) {
            syslog(LOG_WARNING, "TLS %s: %s", qPrintable(host), qPrintable(error.errorString()));
            qWarning().noquote() << "YouTube TLS" << host << error.errorString();
        }
    });
}
