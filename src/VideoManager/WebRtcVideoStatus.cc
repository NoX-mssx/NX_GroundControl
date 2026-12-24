#include "WebRtcVideoStatus.h"

#include <QtCore/QCoreApplication>
#include <QtQml/QJSEngine>

namespace {

WebRtcVideoStatus* s_instance = nullptr;

/// An outage shorter than this (the stream came back by itself) is not reported
constexpr qint64 kNoticeAfterMs = 10000;
/// A stream is reported at most once in this time; its drops meanwhile are counted into the next notice
constexpr qint64 kQuietMs = 5 * 60 * 1000;

}  // namespace

WebRtcVideoStatus::WebRtcVideoStatus(QObject* parent) : QObject(parent)
{
    s_instance = this;
    _clock.start();
    _timer.setInterval(1000);
    (void) connect(&_timer, &QTimer::timeout, this, &WebRtcVideoStatus::_check);
}

WebRtcVideoStatus* WebRtcVideoStatus::instance()
{
    if (!s_instance) {
        (void) new WebRtcVideoStatus(QCoreApplication::instance());
    }
    return s_instance;
}

WebRtcVideoStatus* WebRtcVideoStatus::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);

    WebRtcVideoStatus* const status = instance();
    QJSEngine::setObjectOwnership(status, QJSEngine::CppOwnership);
    return status;
}

void WebRtcVideoStatus::reportProblem(const QString& stream, const QString& reason, bool lasting)
{
    StreamState& state = _streams[stream];
    if (state.outageSinceMs == 0) {
        state.outageSinceMs = qMax<qint64>(_clock.elapsed(), 1);
        state.noticed = false;
    }
    if (lasting && (state.reason != reason)) {
        // Another problem than the one told last: not held back by it
        state.noticed = false;
        state.lastNoticeMs = -1;
    }
    state.reason = reason;
    state.lasting = lasting;
    if (!_timer.isActive()) {
        _timer.start();
    }
}

void WebRtcVideoStatus::reportWorking(const QString& stream)
{
    StreamState& state = _streams[stream];
    if ((state.outageSinceMs != 0) && state.seen) {
        state.dropsMs.append(_clock.elapsed());
    }
    state.outageSinceMs = 0;
    state.noticed = false;
    state.seen = true;
}

void WebRtcVideoStatus::reportStopped(const QString& stream)
{
    const auto it = _streams.find(stream);
    if (it == _streams.end()) {
        return;
    }
    // Drops and the last notice stay: picking the stream again does not start the count over
    it->outageSinceMs = 0;
    it->noticed = false;
    it->seen = false;
}

void WebRtcVideoStatus::_check()
{
    const qint64 now = _clock.elapsed();
    bool outages = false;
    for (auto it = _streams.begin(); it != _streams.end(); ++it) {
        StreamState& state = it.value();
        while (!state.dropsMs.isEmpty() && ((now - state.dropsMs.constFirst()) > kQuietMs)) {
            state.dropsMs.removeFirst();
        }
        if (state.outageSinceMs == 0) {
            continue;
        }
        outages = true;
        const qint64 outageMs = now - state.outageSinceMs;
        const bool quiet = (state.lastNoticeMs >= 0) && ((now - state.lastNoticeMs) < kQuietMs);
        if (state.noticed || (!state.lasting && (outageMs < kNoticeAfterMs)) || quiet) {
            continue;
        }
        state.noticed = true;
        state.lastNoticeMs = now;
        if (state.lasting) {
            emit problem(it.key(), state.reason);
            continue;
        }
        QString text = tr("no picture for %1 s - %2").arg(outageMs / 1000).arg(state.reason);
        if (!state.dropsMs.isEmpty()) {
            text += QStringLiteral(". ") + tr("Drops in the last 5 minutes: %1").arg(state.dropsMs.count());
        }
        emit problem(it.key(), text);
    }
    if (!outages) {
        _timer.stop();
    }
}
