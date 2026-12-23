#pragma once

#include <QNetworkRequest>

class QNetworkAccessManager;

QNetworkRequest youtubeHttpsRequest(const QUrl &url);
void logYouTubeTlsErrors(QNetworkAccessManager &network);
