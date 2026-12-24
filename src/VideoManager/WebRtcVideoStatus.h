#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QTimer>
#include <QtQmlIntegration/QtQmlIntegration>

class QJSEngine;
class QQmlEngine;

/// Problems of the WebRTC (WHEP) video streams, for the "!" of the drive screen. The receiver reconnects by
/// itself every 2 s, and the stream server closes its viewers whenever the vehicle's camera feed drops, so a stream
/// that comes back within kNoticeAfterMs lights nothing. A longer outage gives one notice with the reason of the
/// latest failed attempt, and a stream gives at most one notice in kQuietMs, which tells how often it dropped.
/// A problem of the settings, which no reconnection solves (a certificate not trusted), is told at once.
class WebRtcVideoStatus : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static WebRtcVideoStatus* instance();
    static WebRtcVideoStatus* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    /// An attempt failed or the picture stopped
    /// @param stream short name of the stream, the path of its WHEP address ("front-sd")
    /// @param lasting the stream does not come back by itself
    void reportProblem(const QString& stream, const QString& reason, bool lasting = false);
    /// Frames arrive again: the outage of @p stream is over
    void reportWorking(const QString& stream);
    /// The stream was closed on purpose (another stream picked, the vehicle gone): its outage is no longer one
    void reportStopped(const QString& stream);

signals:
    void problem(const QString& stream, const QString& reason);

private:
    explicit WebRtcVideoStatus(QObject* parent = nullptr);

    struct StreamState
    {
        qint64 outageSinceMs = 0;  ///< When the current outage began, 0 while the picture comes
        QString reason;            ///< Why the latest attempt failed
        bool lasting = false;      ///< The latest attempt failed for good, not for a moment
        bool noticed = false;      ///< The current outage was reported
        bool seen = false;         ///< Frames came since the stream was opened: a later outage is a drop
        qint64 lastNoticeMs = -1;  ///< When the stream was last reported, -1 never
        QList<qint64> dropsMs;     ///< When outages of the stream ended, within kQuietMs
    };

    void _check();

    QHash<QString, StreamState> _streams;
    QTimer _timer;
    QElapsedTimer _clock;
};
