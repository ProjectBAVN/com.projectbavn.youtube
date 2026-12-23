#include <QByteArray>
#include <QFileInfo>
#include <QGuiApplication>
#include <QObject>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QPointer>
#include <QQuickImageProvider>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>
#include <syslog.h>

#include "YouTubeBackend.h"
#include "leopard/LafCore.hpp"
#include "leopard/LafMessage.hpp"
#include "leopard/Window.hpp"

namespace {

constexpr unsigned int kDefaultSurfaceId = 1507000;

leopard::Window *window = 0;
QQmlApplicationEngine *qmlEngine = 0;
unsigned long long lastRequestId = 0;

void setQuickWindowVisible(bool visible)
{
    if (!qmlEngine)
        return;
    for (QObject *obj : qmlEngine->rootObjects()) {
        if (QQuickWindow *qw = qobject_cast<QQuickWindow *>(obj)) {
            if (visible) {
                qw->show();
                qw->raise();
            } else {
                qw->hide();
            }
        }
    }
}

void hideSurface(unsigned long long requestId)
{
    setQuickWindowVisible(false);
    if (window)
        window->requestHide(requestId ? requestId : lastRequestId);
}

} // namespace

YouTubeBackend *youtube = 0;

class AppBridge : public QObject
{
    Q_OBJECT
public:
    explicit AppBridge(QObject *parent = 0) : QObject(parent) {}

    Q_INVOKABLE void returnToLauncher()
    {
        if (youtube)
            youtube->stopPlayback();
        const QString targetApp = QStringLiteral("com.lge.bavn.homescreen");
        const QString dbusSend = QFileInfo::exists(QStringLiteral("/usr/bin/dbus-send"))
                                     ? QStringLiteral("/usr/bin/dbus-send")
                                     : QStringLiteral("dbus-send");
        QProcess::startDetached(
            dbusSend,
            QStringList()
                << QStringLiteral("--system")
                << QStringLiteral("--print-reply")
                << QStringLiteral("--dest=com.lge.AppManager")
                << QStringLiteral("/com/lge/AppManager")
                << QStringLiteral("com.lge.AppManager.launch")
                << QStringLiteral("string:") + targetApp
                << QStringLiteral("string:{\"windowType\":\"NORMAL\",\"visible\":true}"));
        QTimer::singleShot(150, []() {
            hideSurface(0);
        });
    }
};

namespace {

class VideoFrameProvider : public QQuickImageProvider
{
public:
    explicit VideoFrameProvider(YouTubeBackend *backend)
        : QQuickImageProvider(Image), m_backend(backend) {}

    QImage requestImage(const QString &, QSize *size, const QSize &) override
    {
        const QImage image = m_backend ? m_backend->videoFrame() : QImage();
        if (size)
            *size = image.size();
        return image;
    }

private:
    QPointer<YouTubeBackend> m_backend;
};

class QrImageProvider : public QQuickImageProvider
{
public:
    explicit QrImageProvider(YouTubeBackend *backend)
        : QQuickImageProvider(Image), m_backend(backend) {}

    QImage requestImage(const QString &, QSize *size, const QSize &) override
    {
        const QImage image = m_backend ? m_backend->qrImage() : QImage();
        if (size)
            *size = image.size();
        return image;
    }

private:
    QPointer<YouTubeBackend> m_backend;
};

AppBridge *bridge = 0;
bool initialized = false;
bool qmlLoaded = false;

void initApp()
{
    if (initialized)
        return;
    initialized = true;
    qputenv("QT_IVI_SURFACE_ID", QByteArray::number(kDefaultSurfaceId));
    bridge = new AppBridge;
    qmlEngine = new QQmlApplicationEngine;
    youtube = new YouTubeBackend(qmlEngine);
    qmlEngine->addImageProvider(QStringLiteral("youtube-video"), new VideoFrameProvider(youtube));
    qmlEngine->addImageProvider(QStringLiteral("youtube-qr"), new QrImageProvider(youtube));
    qmlEngine->rootContext()->setContextProperty(QStringLiteral("AppBridge"), bridge);
    qmlEngine->rootContext()->setContextProperty(QStringLiteral("YouTube"), youtube);
}

void showSurface(unsigned long long requestId, unsigned int screenId)
{
    lastRequestId = requestId;
    if (!window) {
        window = new leopard::Window(kDefaultSurfaceId);
        window->setType("NORMAL");
        window->setScreen(screenId);
        window->setState(leopard::Window::NORMAL);
    }
    if (!window->requestShow(requestId))
        return;
    if (!qmlLoaded) {
        qmlLoaded = true;
        qmlEngine->load(QUrl(QStringLiteral("qrc:/qml/main.qml")));
    } else {
        setQuickWindowVisible(true);
    }
    if (youtube)
        youtube->notifySurfaceShown();
}

bool onInitialize(const leopard::LafMessage &message)
{
    initApp();
    if (message.GetVisible())
        showSurface(message.GetRequestId(), message.GetScreenId());
    else
        hideSurface(message.GetRequestId());
    return true;
}

void onRelaunch(const leopard::LafMessage &message)
{
    initApp();
    if (message.GetVisible())
        showSurface(message.GetRequestId(), message.GetScreenId());
    else
        hideSurface(message.GetRequestId());
}

} // namespace

int main(int argc, char **argv)
{
    openlog("medianav-youtube", LOG_PID, LOG_USER);
    QGuiApplication app(argc, argv, 0x050602);
    qRegisterMetaType<QQuickWindow *>("QQuickWindow*");

    leopard::LafCore *lafCore = new leopard::LafCore(argc, argv);
    lafCore->SetOnInitializeHandler(&onInitialize);
    lafCore->SetOnRelaunchHandler(&onRelaunch);

    QTimer::singleShot(2000, []() {
        if (!initialized) {
            initApp();
            showSurface(1, 0);
        }
    });

    return app.exec();
}

#include "main.moc"
