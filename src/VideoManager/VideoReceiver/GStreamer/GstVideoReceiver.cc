//-----------------------------------------------------------------------------
// Our pipeline look like this:
//
//              +-->queue-->_decoderValve[-->_decoder-->_videoSink]
//              |
// _source-->_tee
//              |
//              +-->queue-->_recorderValve[-->_fileSink]
//-----------------------------------------------------------------------------

#include "GstVideoReceiver.h"

#include "HwBuffers/common/HwBuffers.h"

#include "GStreamerHelpers.h"
#include "GstSourceFactory.h"
#ifdef QGC_GST_WHEP
#include "GStreamerLogging.h"
#include "GstWhepSource.h"
#include "WebRtcVideoStatus.h"
#endif
#include "QGCLoggingCategory.h"
#include "QGCQVideoSinkController.h"

#include <QtCore/QDateTime>
#include <QtCore/QMutexLocker>
#include <QtCore/QUrl>
#include <QtQuick/QQuickItem>

#include <algorithm>
#include <array>

#include <gst/gst.h>
#include <gst/video/video.h>

QGC_LOGGING_CATEGORY(GstVideoReceiverLog, "Video.GStreamer.GstVideoReceiver")

namespace {
// WebRTC (WHEP): a stream that gave frames and stops for this long is opened again. A shorter pause is waited out
// in the same session, as a browser does: the picture comes back with the next key frame, while a new session
// takes seconds to set up. A session the server ends or that fails is opened again at once (GstWhepSource).
constexpr qint64 kWhepNoFramesMs = 10000;
// Until the first frame: the server starts an on-demand stream (HD) first, which takes 5–10 s
constexpr qint64 kWhepFirstFrameMs = 20000;
// For this long after the first frame a pause is waited out, as the WHEP session does after connecting: the server
// may still be bringing the stream up
constexpr qint64 kWhepSettleMs = 10000;
// WebRTC reconnects at this fixed pace instead of the growing RTSP backoff
constexpr int kWhepReconnectSec = 2;
// NX: after a camera refuses the login of an RTSP address, its next attempts wait this long, the last value from then on.
// Cameras lock the account after a few wrong logins (Dahua answers 403 then), and every attempt counts.
constexpr std::array<int, 4> kLoginRetrySec = {30, 60, 120, 300};
// kEosTimeoutNs: bus wait budget for EOS/ERROR during stop(); 3 s covers slow hw decoders.
constexpr GstClockTime kEosTimeoutNs = 3 * GST_SECOND;

// While smoothing, frames are shown at once until FramePacer has measured enough of them: any frame up to this late
constexpr GstClockTimeDiff kShowAtOnceNs = 10 * GST_SECOND;

// The basesink that shows the frames: the sink itself, or the one inside a sink bin (new reference)
GstElement* innerBaseSink(GstElement* sink)
{
    if (GST_IS_BASE_SINK(sink)) {
        return GST_ELEMENT(gst_object_ref(sink));
    }
    if (!GST_IS_BIN(sink)) {
        return nullptr;
    }
    GstElement* found = nullptr;
    GstIterator* const it = gst_bin_iterate_sinks(GST_BIN(sink));
    GValue item = G_VALUE_INIT;
    while (!found && it && (gst_iterator_next(it, &item) == GST_ITERATOR_OK)) {
        GstElement* const child = GST_ELEMENT(g_value_get_object(&item));
        if (GST_IS_BASE_SINK(child)) {
            found = GST_ELEMENT(gst_object_ref(child));
        }
        g_value_reset(&item);
    }
    g_value_unset(&item);
    if (it) {
        gst_iterator_free(it);
    }
    return found;
}

// Refs the element's first src pad into *userData and stops iterating. Resync is handled
// internally by gst_element_foreach_src_pad (unlike a bare gst_iterator_next loop).
gboolean grabFirstSrcPad(GstElement * /*element*/, GstPad *pad, gpointer userData)
{
    *static_cast<GstPad **>(userData) = GST_PAD(gst_object_ref(pad));
    return FALSE;
}

bool isRecoverableH265PaciError(GstMessage *msg, const GError *error, const gchar *debug)
{
    if (!msg || !error || (error->domain != GST_STREAM_ERROR) || (error->code != GST_STREAM_ERROR_FORMAT) ||
        !debug || !g_strrstr(debug, "NAL unit type 50 not supported yet")) {
        return false;
    }

    GstObject *src = GST_MESSAGE_SRC(msg);
    if (!src || !GST_IS_ELEMENT(src)) {
        return false;
    }

    GstElementFactory *factory = gst_element_get_factory(GST_ELEMENT(src));
    return factory && (g_strcmp0(GST_OBJECT_NAME(factory), "rtph265depay") == 0);
}

// rtspsrc's answer to a login the camera refused: 401 (wrong user name or password) or 403 (account locked)
bool isLoginRefusal(GstMessage *msg, const GError *error, const gchar *debug)
{
    if (!msg || !error || (error->domain != GST_RESOURCE_ERROR)) {
        return false;
    }
    if ((error->code != GST_RESOURCE_ERROR_NOT_AUTHORIZED) && !(debug && g_strrstr(debug, "Forbidden (403)"))) {
        return false;
    }

    GstObject *src = GST_MESSAGE_SRC(msg);
    if (!src || !GST_IS_ELEMENT(src)) {
        return false;
    }
    GstElementFactory *factory = gst_element_get_factory(GST_ELEMENT(src));
    return factory && (g_strcmp0(GST_OBJECT_NAME(factory), "rtspsrc") == 0);
}

// Sets an enum or flags property of @p object to @p nick, if the object has the property and the value
bool setByNick(GObject* object, const char* property, const char* nick)
{
    GParamSpec* const spec = g_object_class_find_property(G_OBJECT_GET_CLASS(object), property);
    if (!spec) {
        return false;
    }
    const bool known =
        (G_IS_PARAM_SPEC_ENUM(spec) && g_enum_get_value_by_nick(G_PARAM_SPEC_ENUM(spec)->enum_class, nick)) ||
        (G_IS_PARAM_SPEC_FLAGS(spec) && g_flags_get_value_by_nick(G_PARAM_SPEC_FLAGS(spec)->flags_class, nick));
    if (known) {
        gst_util_set_object_arg(object, property, nick);
    }
    return known;
}

// An error message on one line: the element that posted it (name, and factory when the name does not show it),
// the message, and the debug text, whose "streaming stopped, reason not-linked / not-negotiated" and element path
// tell which link failed
QString describeError(GstMessage* msg, const GError* error, const gchar* debug)
{
    const gchar* const name = GST_MESSAGE_SRC_NAME(msg);
    QString source = QString::fromUtf8(name);
    GstObject* const src = GST_MESSAGE_SRC(msg);
    if (src && GST_IS_ELEMENT(src)) {
        if (GstElementFactory* const factory = gst_element_get_factory(GST_ELEMENT(src))) {
            const gchar* const factoryName = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
            if (factoryName && !(name && g_str_has_prefix(name, factoryName))) {
                source += QStringLiteral(" (%1)").arg(QString::fromUtf8(factoryName));
            }
        }
    }
    QString text = QStringLiteral("%1: %2").arg(
        source, error ? QString::fromUtf8(error->message) : QStringLiteral("unknown error"));
    if (error) {
        text += QStringLiteral(" [%1 %2]").arg(QString::fromUtf8(g_quark_to_string(error->domain))).arg(error->code);
    }
    if (debug) {
        text += QStringLiteral(" | debug: %1").arg(QString::fromUtf8(debug).simplified());
    }
    return text;
}

const char* recordingParserFactory(const GstCaps* caps)
{
    if (!caps || gst_caps_is_any(caps) || gst_caps_is_empty(caps)) {
        return nullptr;
    }

    for (guint i = 0; i < gst_caps_get_size(caps); ++i) {
        const GstStructure* structure = gst_caps_get_structure(caps, i);
        if (gst_structure_has_name(structure, "video/x-h264")) {
            return "h264parse";
        }
        if (gst_structure_has_name(structure, "video/x-h265")) {
            return "h265parse";
        }
    }

    return nullptr;
}

} // namespace

GstVideoReceiver::GstVideoReceiver(QObject *parent)
    : VideoReceiver(parent)
    , _worker(new GstVideoWorker(this))
{
    qCDebug(GstVideoReceiverLog) << this;

    _worker->start();
    (void) connect(&_watchdogTimer, &QTimer::timeout, this, &GstVideoReceiver::_watchdog);
}

GstVideoReceiver::~GstVideoReceiver()
{
    stop();
    _worker->shutdown();

    qCDebug(GstVideoReceiverLog) << this;
}

void GstVideoReceiver::start(uint32_t timeout)
{
    if (_needDispatch()) {
        _worker->dispatch([this, timeout]() { start(timeout); });
        return;
    }

    if (_pipeline) {
        qCDebug(GstVideoReceiverLog) << "Already running!" << _uri;
        emit onStartComplete(STATUS_INVALID_STATE);
        return;
    }

    if (_uri.isEmpty()) {
        qCDebug(GstVideoReceiverLog) << "Failed because URI is not specified";
        emit onStartComplete(STATUS_INVALID_URL);
        return;
    }

    // NX: the camera refused the login of this address; the video manager asks again every second, and every
    // attempt is one more wrong login towards the camera's lockout. One start waits for the time set by
    // _noteLoginRefused; a stop() meanwhile cancels it.
    if ((_loginRefusals.load(std::memory_order_relaxed) > 0) && (_uri == _loginRefusedUri)) {
        const qint64 waitMs = _loginRetryAtMs - QDateTime::currentMSecsSinceEpoch();
        if (waitMs > 0) {
            if (!_loginRetryPending) {
                _loginRetryPending = true;
                const quint64 epoch = _reconnectEpoch.load(std::memory_order_relaxed);
                QMetaObject::invokeMethod(this, [this, epoch, waitMs, timeout]() {
                    QTimer::singleShot(static_cast<int>(waitMs), this, [this, epoch, timeout]() {
                        _worker->dispatch([this, epoch, timeout]() {
                            _loginRetryPending = false;
                            if (epoch == _reconnectEpoch.load(std::memory_order_relaxed)) {
                                start(timeout);
                            }
                        });
                    });
                }, Qt::QueuedConnection);
            }
            return;
        }
    }

    _timeout = timeout;
    // NX: outside low-latency mode the jitter buffer holds late packets instead of dropping them. Over
    // Starlink, packets often arrive later than the buffer; dropping them leaves holes that decode grey.
    _buffer = lowLatency() ? -1 : 1;
    // Copied once per start: the settings thread may change tuning() while this pipeline runs.
    _activeTuning = tuning();
#ifdef QGC_GST_WHEP
    _isWhep = GStreamer::Whep::isWhepUrl(_uri);
#endif

    qCDebug(GstVideoReceiverLog) << "Starting" << _uri << ", lowLatency" << lowLatency() << ", timeout" << _timeout;

    // GST_DEBUG_BIN_TO_DOT_FILE is a no-op unless GST_DEBUG_DUMP_DOT_DIR is set; surface that
    // once per process so field debugging doesn't require re-reading the source.
    [[maybe_unused]] static const bool dotDirHinted = []() {
        if (qgetenv("GST_DEBUG_DUMP_DOT_DIR").isEmpty()) {
            qCInfo(GstVideoReceiverLog).noquote()
                << "Pipeline dot-graph dumps are disabled. Set GST_DEBUG_DUMP_DOT_DIR=/path/to/dir to enable.";
        }
        return true;
    }();

    _endOfStream = false;

    bool running = false;
    bool pipelineUp = false;

    GstElement *decoderQueue = nullptr;
    GstElement *recorderQueue = nullptr;

    do {
        _tee = gst_element_factory_make("tee", nullptr);
        if (!_tee)  {
            qCCritical(GstVideoReceiverLog) << "gst_element_factory_make('tee') failed";
            break;
        }

        GstPad *pad = gst_element_get_static_pad(_tee, "sink");
        if (!pad) {
            qCCritical(GstVideoReceiverLog) << "gst_element_get_static_pad() failed";
            break;
        }

        _lastSourceFrameTime = 0;
        _lastSourceFrameMs = 0;
        _firstSourceFrameMs = 0;
        _whepStartMs = 0;
        _lastKeyframeMs = 0;
        _behindMs.store(0, std::memory_order_relaxed);
        _behindTicks = 0;
        _behindReported = false;
        {
            QMutexLocker locker(&_timingMutex);
            std::fill(std::begin(_arrivals), std::end(_arrivals), FrameArrival());
            _arrivalNext = 0;
            _timing = TimingWindow();
        }
        _timingLoggedMs = 0;
        _insideBehindWindows = 0;

        _teeProbeId = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, _teeProbe, this, nullptr);
        gst_clear_object(&pad);
        if (_teeProbeId == 0) {
            // _teeProbe updates _lastSourceFrameTime; without it the watchdog timer fires spuriously instead of reporting a real failure.
            qCCritical(GstVideoReceiverLog) << "gst_pad_add_probe(_teeProbe) failed";
            break;
        }

        decoderQueue = gst_element_factory_make("queue", nullptr);
        if (!decoderQueue)  {
            qCCritical(GstVideoReceiverLog) << "gst_element_factory_make('queue') failed";
            break;
        }

        // NX: non-leaky, as in stock QGC. This queue holds compressed frames; dropping one leaves the
        // decoder without a reference picture, and everything up to the next key frame decodes grey.
        // Over Starlink, frames arrive in bursts after each short stall, which overflowed the old
        // two-buffer leaky queue. Late frames are still dropped after decoding, by the video sink.
        // "Drop late video" asks for the leaky queue anyway (as the Termit app has it): the burst is
        // dropped and the picture stays live, smeared until the next key frame by a software decoder.
        if (_activeTuning.dropLate) {
            g_object_set(decoderQueue, "leaky", 2 /* downstream: the oldest go */, "max-size-buffers", 2u,
                         "max-size-time", static_cast<guint64>(0), "max-size-bytes", 0u, nullptr);
        }

        _decoderValve = gst_element_factory_make("valve", nullptr);
        if (!_decoderValve)  {
            qCCritical(GstVideoReceiverLog) << "gst_element_factory_make('valve') failed";
            break;
        }

        g_object_set(_decoderValve,
                     "drop", TRUE,
                     nullptr);

        recorderQueue = gst_element_factory_make("queue", nullptr);
        if (!recorderQueue)  {
            qCCritical(GstVideoReceiverLog) << "gst_element_factory_make('queue') failed";
            break;
        }

        _recorderValve = gst_element_factory_make("valve", nullptr);
        if (!_recorderValve) {
            qCCritical(GstVideoReceiverLog) << "gst_element_factory_make('valve') failed";
            break;
        }

        g_object_set(_recorderValve,
                     "drop", TRUE,
                     nullptr);
        // Preserve stream-start/caps/segment events while buffers are dropped. When recording
        // starts later, the newly linked parser receives the negotiated codec configuration.
        gst_util_set_object_arg(G_OBJECT(_recorderValve), "drop-mode", "forward-sticky-events");

        _pipeline = gst_pipeline_new("receiver");
        if (!_pipeline) {
            qCCritical(GstVideoReceiverLog) << "gst_pipeline_new() failed";
            break;
        }

        g_object_set(_pipeline,
                     "message-forward", TRUE,
                     nullptr);

        GStreamer::SourceFactory::Config sourceConfig;
        sourceConfig.jitterBuffer = (_buffer < 0)
            ? GStreamer::SourceFactory::JitterBuffer::None
            : (_buffer == 0
                ? GStreamer::SourceFactory::JitterBuffer::DropOnLatency
                : GStreamer::SourceFactory::JitterBuffer::Buffered);
        if (_activeTuning.dropLate) {
            sourceConfig.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::DropOnLatency;
        }
        sourceConfig.latencyMs = _rtpJitterLatencyMs;
        // do-retransmission needs ≥40 ms latency headroom over the default 20 ms rtx-delay;
        // forcibly disable for sub-frame latency configurations to avoid retransmit storms.
        sourceConfig.doRetransmission = (_rtpJitterLatencyMs >= 40) && (sourceConfig.jitterBuffer != GStreamer::SourceFactory::JitterBuffer::None);
        sourceConfig.srtLatencyMs = _activeTuning.srtLatencyMs;
        sourceConfig.webrtcLatencyMs = _activeTuning.webrtcLatencyMs;
        sourceConfig.rtspUdp = _activeTuning.rtspUdp;
        sourceConfig.rtspDropOnLatency = !_syncsToClock();
        sourceConfig.audio = audioEnabled();
        sourceConfig.audioMuted = audioMuted();
        _source = GStreamer::SourceFactory::create(_uri, sourceConfig);
        if (!_source) {
            qCCritical(GstVideoReceiverLog) << "SourceFactory::create() failed";
            break;
        }
        if (_activeTuning.catchUpMs > 0) {
            _watchStreamLag(_source);
        }

        gst_bin_add_many(GST_BIN(_pipeline), _source, _tee, decoderQueue, _decoderValve, recorderQueue, _recorderValve, nullptr);
        _decoderQueue = decoderQueue;

        pipelineUp = true;

        GstPad *srcPad = nullptr;
        (void) gst_element_foreach_src_pad(_source, grabFirstSrcPad, &srcPad);

        if (srcPad) {
            _onNewSourcePad(srcPad);
            gst_clear_object(&srcPad);
        } else {
            (void) g_signal_connect(_source, "pad-added", G_CALLBACK(_onNewPad), this);
        }

        if (!gst_element_link_many(_tee, decoderQueue, _decoderValve, nullptr)) {
            qCCritical(GstVideoReceiverLog) << "Unable to link decoder queue";
            break;
        }

        // NX: the decoder must start from a key frame. Frames before it reference pictures the decoder
        // never saw and come out grey; on every start and reconnect that was a grey flash.
        if (GstPad *valveSrc = gst_element_get_static_pad(_decoderValve, "src")) {
            (void) gst_pad_add_probe(valveSrc, GST_PAD_PROBE_TYPE_BUFFER, _decoderKeyframeGate, this, nullptr);
            gst_object_unref(valveSrc);
        }

        if (!gst_element_link_many(_tee, recorderQueue, _recorderValve, nullptr)) {
            qCCritical(GstVideoReceiverLog) << "Unable to link recorder queue";
            break;
        }

        GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(_pipeline));
        if (bus) {
            gst_bus_enable_sync_message_emission(bus);
            (void) g_signal_connect(bus, "sync-message", G_CALLBACK(_onBusMessage), this);
            // HwBuffers facade chains every compiled context bridge so they don't clobber each
            // other via gst_bus_set_sync_handler. Must run before GST_STATE_PLAYING — upstream
            // queries context during PAUSED→PLAYING. No-op when no bridge-using GPU path is compiled.
            gst_bus_set_sync_handler(bus, HwBuffers::onBusSyncMessage, nullptr, nullptr);
            gst_clear_object(&bus);
        }

        GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-initial");
        running = (gst_element_set_state(_pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    } while(0);

    if (!running) {
        qCCritical(GstVideoReceiverLog) << "Failed";

        if (_pipeline) {
            (void) gst_element_set_state(_pipeline, GST_STATE_NULL);
            (void) gst_element_get_state(_pipeline, nullptr, nullptr, GST_CLOCK_TIME_NONE);
            gst_clear_object(&_pipeline);
        }
        _decoderQueue = nullptr;

        if (!pipelineUp) {
            gst_clear_object(&_recorderValve);
            gst_clear_object(&recorderQueue);
            gst_clear_object(&_decoderValve);
            gst_clear_object(&decoderQueue);
            gst_clear_object(&_tee);
            gst_clear_object(&_source);
        }

        emit onStartComplete(STATUS_FAIL);
    } else {
        GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-started");
        qCDebug(GstVideoReceiverLog) << "Started" << _uri;

        // _watchdogTimer lives on `this` (GUI thread); the emit runs synchronously on the
        // worker thread, so the timer start has to be queued separately or QObject warns.
        QMetaObject::invokeMethod(this, [this]() { _watchdogTimer.start(1000); }, Qt::QueuedConnection);
        emit onStartComplete(STATUS_OK);
    }
}

void GstVideoReceiver::stop()
{
    _stop(false);
}

void GstVideoReceiver::_stop(bool toRetry)
{
    if (_needDispatch()) {
        _worker->dispatch([this, toRetry]() { _stop(toRetry); });
        return;
    }

    if (_uri.isEmpty()) {
        qCDebug(GstVideoReceiverLog) << "Stop called on empty URI (no-op)";
        return;
    }

    qCDebug(GstVideoReceiverLog) << "Stopping" << _uri;

#ifdef QGC_GST_WHEP
    // Closed on purpose, not torn down to try again: a WebRTC outage of this stream is over
    if (_isWhep && !toRetry) {
        const QString stream = GStreamer::Whep::streamName(_uri);
        QMetaObject::invokeMethod(this, [stream]() { WebRtcVideoStatus::instance()->reportStopped(stream); },
                                  Qt::QueuedConnection);
    }
#endif

    // Bump the epoch synchronously (atomic — no GUI thread needed) so any in-flight reconnect lambda
    // is superseded before this stop() returns; cross-callsite QueuedConnection FIFO is not guaranteed.
    _reconnectEpoch.fetch_add(1, std::memory_order_relaxed);
    // Only _watchdogTimer.stop() must run on the GUI thread (the timer lives on `this`).
    QMetaObject::invokeMethod(this, [this]() { _watchdogTimer.stop(); }, Qt::QueuedConnection);

    if (_teeProbeId != 0) {
        if (_tee) {
            GstPad *sinkpad = gst_element_get_static_pad(_tee, "sink");
            if (sinkpad) {
                gst_pad_remove_probe(sinkpad, _teeProbeId);
                gst_clear_object(&sinkpad);
            }
        }
        _teeProbeId = 0;
    }

    if (_pipeline) {
        GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(_pipeline));
        if (bus) {
            gst_bus_disable_sync_message_emission(bus);
            (void) g_signal_handlers_disconnect_by_data(bus, this);

            gboolean recordingValveClosed = TRUE;
            g_object_get(_recorderValve, "drop", &recordingValveClosed, nullptr);

            if (!recordingValveClosed) {
                (void) gst_element_send_event(_pipeline, gst_event_new_eos());

                // Wait for splitmuxsink to actually finalize its current fragment. async-finalize
                // pushes muxer teardown off the streaming thread; the splitmuxsink-fragment-closed
                // element message is posted (via message-forward=TRUE) exactly when the muxer's
                // state has gone NULL. EOS is the fallback for older builds / unexpected paths;
                // ERROR breaks out so we don't burn the full budget on a known failure. Track
                // elapsed time so unrelated ELEMENT messages don't abort the wait early.
                const GstClockTime deadline = kEosTimeoutNs;
                const qint64 startMs = QDateTime::currentMSecsSinceEpoch();
                bool finalized = false;
                for (;;) {
                    const qint64 elapsedNs = (QDateTime::currentMSecsSinceEpoch() - startMs)
                                             * qint64(GST_MSECOND);
                    if (elapsedNs >= qint64(deadline)) break;
                    const GstClockTime remaining = GstClockTime(qint64(deadline) - elapsedNs);
                    GstMessage *msg = gst_bus_timed_pop_filtered(bus, remaining,
                            (GstMessageType)(GST_MESSAGE_EOS | GST_MESSAGE_ERROR | GST_MESSAGE_ELEMENT));
                    if (!msg) break;
                    switch (GST_MESSAGE_TYPE(msg)) {
                    case GST_MESSAGE_ELEMENT: {
                        const GstStructure *s = gst_message_get_structure(msg);
                        if (s && gst_structure_has_name(s, "splitmuxsink-fragment-closed")) {
                            qCDebug(GstVideoReceiverLog) << "splitmuxsink fragment finalized";
                            finalized = true;
                        }
                        break;
                    }
                    case GST_MESSAGE_EOS:
                        qCDebug(GstVideoReceiverLog) << "End of stream received (fallback path)";
                        finalized = true;
                        break;
                    case GST_MESSAGE_ERROR:
                        qCCritical(GstVideoReceiverLog) << "Error stopping pipeline!";
                        finalized = true;
                        break;
                    default:
                        break;
                    }
                    gst_clear_message(&msg);
                    if (finalized) break;
                }
                if (!finalized) {
                    qCWarning(GstVideoReceiverLog) << "splitmuxsink finalize signal not received within"
                                                   << (kEosTimeoutNs / GST_MSECOND)
                                                   << "ms — forcing pipeline NULL (recording may be truncated; "
                                                   << "faststart + reserved-moov-update-period keep the file playable)";
                }
            }

            gst_clear_object(&bus);
        } else {
            qCCritical(GstVideoReceiverLog) << "gst_pipeline_get_bus() failed";
        }

        (void) gst_element_set_state(_pipeline, GST_STATE_NULL);
        (void) gst_element_get_state(_pipeline, nullptr, nullptr, GST_CLOCK_TIME_NONE);

        // FIXME: check if branch is connected and remove all elements from branch
        if (_fileSink) {
           _shutdownRecordingBranch();
        }

        if (_videoSink) {
            _shutdownDecodingBranch();
        }

        GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-stopped");

        // Lock before nulling so an in-flight _onBusMessage on the streaming thread cannot read
        // a half-destroyed _pipeline. _acquirePipelineRef takes its own ref under the same lock.
        {
            QMutexLocker lock(&_pipelineMutex);
            gst_clear_object(&_pipeline);
            _pipeline = nullptr;
        }

        _recorderValve = nullptr;
        _decoderValve = nullptr;
        _decoderQueue = nullptr;
        _tee = nullptr;
        _source = nullptr;

        _lastSourceFrameTime = 0;
        _lastSourceFrameMs = 0;
        _firstSourceFrameMs = 0;
        _whepStartMs = 0;
        _lastKeyframeMs = 0;

        if (_streaming) {
            _streaming = false;
            qCDebug(GstVideoReceiverLog) << "Streaming stopped" << _uri;
            emit streamingChanged(_streaming);
        } else {
            qCDebug(GstVideoReceiverLog) << "Streaming did not start" << _uri;
        }
    }

    qCDebug(GstVideoReceiverLog) << "Stopped" << _uri;

    if (const HwBuffers::PathStats hwStats = HwBuffers::formatPathStats(true); hwStats.totalDelivered > 0) {
        qCInfo(GstVideoReceiverLog).noquote()
            << "HW path stats" << _uri << hwStats.line + HwBuffers::takeExtraPathStats();
    }

    emit onStopComplete(STATUS_OK);
}

void GstVideoReceiver::startDecoding(void *sink)
{
    if (!sink) {
        qCCritical(GstVideoReceiverLog) << "VideoSink is NULL" << _uri;
        return;
    }

    if (_needDispatch()) {
        _worker->dispatch([this, sink]() mutable { startDecoding(sink); });
        return;
    }

    qCDebug(GstVideoReceiverLog) << "Starting decoding" << _uri;

    if (!_widget) {
        qCDebug(GstVideoReceiverLog) << "Video Widget is NULL" << _uri;
        emit onStartDecodingComplete(STATUS_FAIL);
        return;
    }

    if (!_pipeline) {
        gst_clear_object(&_videoSink);
    }

    if (_videoSink || _decoding) {
        qCDebug(GstVideoReceiverLog) << "Already decoding!" << _uri;
        emit onStartDecodingComplete(STATUS_INVALID_STATE);
        return;
    }

    GstElement *videoSink = GST_ELEMENT(sink);
    GstPad *pad = gst_element_get_static_pad(videoSink, "sink");
    if (!pad) {
        qCCritical(GstVideoReceiverLog) << "Unable to find sink pad of video sink" << _uri;
        emit onStartDecodingComplete(STATUS_FAIL);
        return;
    }

    _lastVideoFrameTime = 0;
    _resetVideoSink = true;

    _videoSinkProbeId = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, _videoSinkProbe, this, nullptr);
    gst_clear_object(&pad);

    _videoSink = videoSink;
    gst_object_ref(_videoSink);

    _removingDecoder = false;

    if (!_streaming) {
        emit onStartDecodingComplete(STATUS_OK);
        return;
    }

    _ensureVideoSinkInPipeline();

    if (!_addDecoder(_decoderValve)) {
        qCCritical(GstVideoReceiverLog) << "_addDecoder() failed" << _uri;
        _shutdownDecodingBranch();
        emit onStartDecodingComplete(STATUS_FAIL);
        return;
    }

    _openDecoderValve();

    qCDebug(GstVideoReceiverLog) << "Decoding started" << _uri;

    emit onStartDecodingComplete(STATUS_OK);
}

void GstVideoReceiver::stopDecoding()
{
    if (_needDispatch()) {
        _worker->dispatch([this]() { stopDecoding(); });
        return;
    }

    qCDebug(GstVideoReceiverLog) << "Stopping decoding" << _uri;

    // Gate on _videoSink (set by startDecoding) instead of _decoding (which only flips on
    // first sink-buffer probe). Without this, stopDecoding() called between
    // onStartDecodingComplete(OK) and the first frame returns STATUS_INVALID_STATE and
    // leaves the decoder/sink branch live.
    if (!_pipeline || !_videoSink) {
        qCDebug(GstVideoReceiverLog) << "Not decoding!" << _uri;
        emit onStopDecodingComplete(STATUS_INVALID_STATE);
        return;
    }

    g_object_set(_decoderValve,
                 "drop", TRUE,
                 nullptr);

    _removingDecoder = true;

    const bool ret = _unlinkBranch(_decoderValve);

    // FIXME: it is much better to emit onStopDecodingComplete() after decoding is really stopped
    // (which happens later due to async design) but as for now it is also not so bad...
    emit onStopDecodingComplete(ret ? STATUS_OK : STATUS_FAIL);
}

void GstVideoReceiver::startRecording(const QString &videoFile, FILE_FORMAT format)
{
    if (_needDispatch()) {
        const QString cachedVideoFile = videoFile;
        _worker->dispatch([this, cachedVideoFile, format]() { startRecording(cachedVideoFile, format); });
        return;
    }

    qCDebug(GstVideoReceiverLog) << "Starting recording" << _uri;

    if (!_pipeline) {
        qCDebug(GstVideoReceiverLog) << "Streaming is not active!" << _uri;
        emit onStartRecordingComplete(STATUS_INVALID_STATE);
        return;
    }

    if (_recording) {
        qCDebug(GstVideoReceiverLog) << "Already recording!" << _uri;
        emit onStartRecordingComplete(STATUS_INVALID_STATE);
        return;
    }

    qCDebug(GstVideoReceiverLog) << "New video file:" << videoFile << _uri;

    GstPad* probepad = gst_element_get_static_pad(_recorderValve, "src");
    if (!probepad) {
        qCCritical(GstVideoReceiverLog) << "gst_element_get_static_pad() failed" << _uri;
        emit onStartRecordingComplete(STATUS_FAIL);
        return;
    }

    const auto failRecordingStart = [this, &probepad]() {
        gst_clear_object(&probepad);
        if (_fileSink) {
            (void) gst_element_set_state(_fileSink, GST_STATE_NULL);
            // Safe before and after a successful link. Removing a still-linked bin leaves the
            // valve's src pad attached to a finalized peer and breaks every later retry.
            gst_element_unlink(_recorderValve, _fileSink);
            GstObject* parent = gst_element_get_parent(_fileSink);
            if (parent) {
                (void) gst_bin_remove(GST_BIN(parent), _fileSink);
                gst_clear_object(&parent);
            }
            gst_clear_object(&_fileSink);
        }
        emit onStartRecordingComplete(STATUS_FAIL);
    };

    // forward-sticky-events preserves the exact negotiated caps while the valve is closed. Fall
    // back to a proxied caps query during the narrow startup window before negotiation completes.
    GstCaps* inputCaps = gst_pad_get_current_caps(probepad);
    if (!inputCaps) {
        inputCaps = gst_pad_query_caps(probepad, nullptr);
    }
    _fileSink = _makeFileSink(videoFile, format, inputCaps);
    gst_clear_caps(&inputCaps);
    if (!_fileSink) {
        qCCritical(GstVideoReceiverLog) << "_makeFileSink() failed" << _uri;
        failRecordingStart();
        return;
    }

    _removingRecorder = false;

    if (!gst_bin_add(GST_BIN(_pipeline), _fileSink)) {
        qCCritical(GstVideoReceiverLog) << "gst_bin_add(file sink) failed" << _uri;
        failRecordingStart();
        return;
    }
    (void) gst_object_ref(_fileSink);  // Keep a reference in addition to the pipeline's ownership.

    if (!gst_element_link(_recorderValve, _fileSink)) {
        qCCritical(GstVideoReceiverLog) << "Failed to link valve and file sink" << _uri;
        failRecordingStart();
        return;
    }

    if (!gst_element_sync_state_with_parent(_fileSink)) {
        qCCritical(GstVideoReceiverLog) << "gst_element_sync_state_with_parent(file sink) failed" << _uri;
        failRecordingStart();
        return;
    }

    GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-with-filesink");

    // Install a probe on the recording branch to drop buffers until we hit our first keyframe
    // When we hit our first keyframe, we can offset the timestamps appropriately according to the first keyframe time
    // This will ensure the first frame is a keyframe at t=0, and decoding can begin immediately on playback
    _keyframeWatchId = gst_pad_add_probe(probepad, GST_PAD_PROBE_TYPE_BUFFER, _keyframeWatch, this, nullptr);
    if (_keyframeWatchId == 0) {
        qCCritical(GstVideoReceiverLog) << "gst_pad_add_probe(_keyframeWatch) failed" << _uri;
        failRecordingStart();
        return;
    }
    gst_clear_object(&probepad);

    g_object_set(_recorderValve,
                 "drop", FALSE,
                 nullptr);

    _recordingOutput = videoFile;
    _recording = true;
    qCDebug(GstVideoReceiverLog) << "Recording started" << _uri;
    emit onStartRecordingComplete(STATUS_OK);
    emit recordingChanged(_recording);
}

void GstVideoReceiver::setAudioMuted(bool muted)
{
    VideoReceiver::setAudioMuted(muted);

    if (_needDispatch()) {
        _worker->dispatch([this, muted]() { setAudioMuted(muted); });
        return;
    }

    if (!_pipeline) {
        return;
    }
    if (GstElement *volume = gst_bin_get_by_name(GST_BIN(_pipeline), GStreamer::SourceFactory::kAudioVolumeElementName)) {
        g_object_set(volume, "mute", muted ? TRUE : FALSE, nullptr);
        gst_object_unref(volume);
    }
}

void GstVideoReceiver::stopRecording()
{
    if (_needDispatch()) {
        _worker->dispatch([this]() { stopRecording(); });
        return;
    }

    qCDebug(GstVideoReceiverLog) << "Stopping recording" << _uri;

    if (!_pipeline || !_recording) {
        qCDebug(GstVideoReceiverLog) << "Not recording!" << _uri;
        emit onStopRecordingComplete(STATUS_INVALID_STATE);
        return;
    }

    g_object_set(_recorderValve,
                 "drop", TRUE,
                 nullptr);

    _removingRecorder = true;

    if (!_unlinkBranch(_recorderValve)) {
        _removingRecorder = false;
        emit onStopRecordingComplete(STATUS_FAIL);
        return;
    }

    // EOS event propagates valve→mux→filesink; _shutdownRecordingBranch emits the
    // complete signal once the muxer index is written and the file is closed.
    _recordingStopRequested = true;
}

void GstVideoReceiver::takeScreenshot(const QString &imageFile)
{
    if (_needDispatch()) {
        const QString cachedImageFile = imageFile;
        _worker->dispatch([this, cachedImageFile]() { takeScreenshot(cachedImageFile); });
        return;
    }

    qCDebug(GstVideoReceiverLog) << "taking screenshot" << _uri;

    // FIXME: record screenshot here
    emit onTakeScreenshotComplete(STATUS_NOT_IMPLEMENTED);
}

void GstVideoReceiver::_watchdog()
{
    _worker->dispatch([this]() {
        if (!_pipeline) {
            return;
        }

        const qint64 now = QDateTime::currentSecsSinceEpoch();
        qint64 lastSourceFrameTime = _lastSourceFrameTime.load(std::memory_order_relaxed);
        if (lastSourceFrameTime == 0) {
            lastSourceFrameTime = now;
            _lastSourceFrameTime.store(now, std::memory_order_relaxed);
        }

        if (++_statsTickCounter >= 10) {
            _statsTickCounter = 0;
            if (const HwBuffers::PathStats hwStats = HwBuffers::formatPathStats(false); hwStats.totalDelivered > 0) {
                qCDebug(GstVideoReceiverLog).noquote() << "HW path live" << _uri << hwStats.line;
            }
        }

        // Drain QoS updates accumulated since the last tick (see GST_MESSAGE_QOS).
        if (_qosStatsDirty.exchange(false, std::memory_order_acq_rel)) {
            emit decoderStatsChanged();
        }

        _logVideoTiming();

        // WebRTC: no frames for 3 s once the stream ran past its first 10 s, or none 20 s after the start
        if (_isWhep) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (_whepStartMs == 0) {
                _whepStartMs = nowMs;
            }
            const qint64 lastMs = _lastSourceFrameMs.load(std::memory_order_relaxed);
            const bool started = (lastMs != 0);
            const qint64 silentMs = nowMs - (started ? lastMs : _whepStartMs);
            const bool settling =
                started && ((nowMs - _firstSourceFrameMs.load(std::memory_order_relaxed)) < kWhepSettleMs);
            if (settling) {
                _checkCatchUp();
                return;
            }
            if (silentMs > (started ? kWhepNoFramesMs : kWhepFirstFrameMs)) {
#ifdef QGC_GST_WHEP
                const QString stream = GStreamer::Whep::streamName(_uri);
                qCInfo(GstVideoReceiverLog) << "WebRTC stream" << stream << (started ? "stopped" : "gave no frames") << "for" << silentMs << "ms";
                const QString reason = started ? tr("the frames stopped coming")
                                               : tr("no frames came after connecting");
                QMetaObject::invokeMethod(this, [stream, reason]() { WebRtcVideoStatus::instance()->reportProblem(stream, reason); },
                                          Qt::QueuedConnection);
#endif
                emit timeout();
                _scheduleReconnect("WebRTC watchdog");
                return;
            }
        }

        qint64 elapsed = now - lastSourceFrameTime;
        if (!_isWhep && (elapsed > _timeout)) {
            qCDebug(GstVideoReceiverLog) << "Stream timeout, no frames for" << elapsed << _uri;
            GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-watchdog-timeout");
            emit timeout();
            _scheduleReconnect("source watchdog");
            return;
        }

        if (_decoding && !_removingDecoder) {
            qint64 lastVideoFrameTime = _lastVideoFrameTime.load(std::memory_order_relaxed);
            if (lastVideoFrameTime == 0) {
                lastVideoFrameTime = now;
                _lastVideoFrameTime.store(now, std::memory_order_relaxed);
            }

            elapsed = now - lastVideoFrameTime;
            if (elapsed > (_timeout * 2)) {
                qCDebug(GstVideoReceiverLog) << "Video decoder timeout, no frames for" << elapsed << _uri;
                GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-watchdog-timeout");
                emit timeout();
                _scheduleReconnect("decoder watchdog");
                return;
            }
        }

        _checkCatchUp();
    });
}

void GstVideoReceiver::_checkCatchUp()
{
    // A short stall drains by itself within a few seconds; a link that cannot keep up stays behind
    static constexpr int kCatchUpTicks = 3;

    const int catchUpMs = _activeTuning.catchUpMs;

    // Frames held inside NX for two timing windows in a row (_logVideoTiming)
    if (_pipeline && (catchUpMs > 0) && (_insideBehindWindows >= 2)) {
        _insideBehindWindows = 0;
        if (_fileSink) {
            qCWarning(GstVideoReceiverLog)
                << "Video held" << _insideHeldMs << "ms inside NX; not catching up while recording" << name();
        } else {
            qCWarning(GstVideoReceiverLog)
                << "Video held" << _insideHeldMs << "ms inside NX; reconnecting to catch up" << name();
            // The video manager starts a stopped receiver again
            stop();
            return;
        }
    }

    const qint64 behindMs = _behindMs.load(std::memory_order_relaxed);
    if (!_pipeline || (catchUpMs <= 0) || (behindMs <= catchUpMs)) {
        _behindTicks = 0;
        _behindReported = false;
        return;
    }
    if (++_behindTicks < kCatchUpTicks) {
        return;
    }
    _behindTicks = 0;

    if (_isWhep) {
        // WebRTC holds no backlog in NX that a reconnect would drop: the delay builds up before it (the server or
        // the vehicle's link), and a new session gets the same late picture. Setting one up across a link that lags
        // can take much longer than the lag lasts, so the session is kept, as a browser does.
        if (!_behindReported) {
            _behindReported = true;
            qCInfo(GstVideoReceiverLog) << "Video is" << behindMs
                                        << "ms behind live before NX; keeping the WebRTC session" << name();
        }
        return;
    }

    if (_fileSink) {
        // Reconnecting would end the recording, which does not start again by itself
        if (!_behindReported) {
            _behindReported = true;
            qCInfo(GstVideoReceiverLog) << "Video is" << behindMs << "ms behind live; not catching up while recording" << _uri;
        }
        return;
    }

    qCInfo(GstVideoReceiverLog) << "Video fell" << behindMs << "ms behind live; reconnecting to catch up" << _uri;
    // The video manager starts a stopped receiver again
    stop();
}

void GstVideoReceiver::_watchStreamLag(GstElement *source)
{
    GstElement *element = GST_IS_BIN(source) ? gst_bin_get_by_name(GST_BIN(source), "source")
                                             : GST_ELEMENT(gst_object_ref(source));
    if (!element) {
        return;
    }
    GstElementFactory *factory = gst_element_get_factory(element);
    const gchar *name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : nullptr;
    if ((g_strcmp0(name, "rtspsrc") == 0) || (g_strcmp0(name, "webrtcbin") == 0)) {
        // Both give RTP pads, already through their jitter buffer
        _lagMeter.reset();
        (void) g_signal_connect(element, "pad-added", G_CALLBACK(_onRtspPad), this);
    } else if (g_strcmp0(name, "srtsrc") == 0) {
        // SRT carries MPEG-TS, whose PCR is the media clock
        GstPad *pad = gst_element_get_static_pad(element, "src");
        if (pad) {
            _lagMeter.reset();
            _pcrPid = -1;
            (void) gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
                                     _tsLagProbe, this, nullptr);
            gst_object_unref(pad);
        }
    }
    gst_object_unref(element);
}

void GstVideoReceiver::_onRtspPad(GstElement *element, GstPad *pad, gpointer data)
{
    Q_UNUSED(element);

    auto *self = static_cast<GstVideoReceiver *>(data);
    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps) {
        caps = gst_pad_query_caps(pad, nullptr);
    }
    const GstStructure *structure = (caps && !gst_caps_is_empty(caps)) ? gst_caps_get_structure(caps, 0) : nullptr;
    if (self && structure && (g_strcmp0(gst_structure_get_string(structure, "media"), "video") == 0)) {
        int clockRate = 90000;
        (void) gst_structure_get_int(structure, "clock-rate", &clockRate);
        self->_rtpClockRate.store(clockRate, std::memory_order_relaxed);
        self->_lagMeter.reset();
        self->_behindMs.store(0, std::memory_order_relaxed);
        (void) gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
                                 _rtpLagProbe, self, nullptr);
    }
    if (caps) {
        gst_caps_unref(caps);
    }
}

GstPadProbeReturn GstVideoReceiver::_rtpLagProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    Q_UNUSED(pad);

    auto *self = static_cast<GstVideoReceiver *>(user_data);
    GstBuffer *buf = nullptr;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList *list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
        const guint count = list ? gst_buffer_list_length(list) : 0;
        buf = (count > 0) ? gst_buffer_list_get(list, count - 1) : nullptr;
    } else {
        buf = gst_pad_probe_info_get_buffer(info);
    }

    // RTP fixed header: version in the top two bits of the first byte, time stamp in bytes 4..7
    guint8 header[8];
    if (self && buf && (gst_buffer_extract(buf, 0, header, sizeof(header)) == sizeof(header)) && ((header[0] >> 6) == 2)) {
        const uint32_t timestamp = (static_cast<uint32_t>(header[4]) << 24) | (static_cast<uint32_t>(header[5]) << 16) |
                                   (static_cast<uint32_t>(header[6]) << 8) | static_cast<uint32_t>(header[7]);
        const qint64 nowMs = g_get_monotonic_time() / 1000;
        self->_behindMs.store(self->_lagMeter.add(timestamp, self->_rtpClockRate.load(std::memory_order_relaxed), nowMs),
                              std::memory_order_relaxed);
    }
    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn GstVideoReceiver::_tsLagProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    Q_UNUSED(pad);

    auto *self = static_cast<GstVideoReceiver *>(user_data);
    if (!self) {
        return GST_PAD_PROBE_OK;
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList *list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
        const guint count = list ? gst_buffer_list_length(list) : 0;
        for (guint i = 0; i < count; i++) {
            self->_readTsLag(gst_buffer_list_get(list, i));
        }
    } else {
        self->_readTsLag(gst_pad_probe_info_get_buffer(info));
    }
    return GST_PAD_PROBE_OK;
}

void GstVideoReceiver::_readTsLag(GstBuffer *buf)
{
    static constexpr gsize kPacket = StreamLagMeter::kTsPacketSize;

    GstMapInfo map;
    if (!buf || !gst_buffer_map(buf, &map, GST_MAP_READ)) {
        return;
    }
    // An SRT message normally holds whole packets; find the first one if it does not
    gsize offset = 0;
    while ((offset < kPacket) && (offset < map.size) &&
           !((map.data[offset] == 0x47) && (((offset + kPacket) >= map.size) || (map.data[offset + kPacket] == 0x47)))) {
        offset++;
    }

    const qint64 nowMs = g_get_monotonic_time() / 1000;
    for (; (offset + kPacket) <= map.size; offset += kPacket) {
        uint16_t pid = 0;
        uint64_t base = 0;
        bool discontinuity = false;
        if (!StreamLagMeter::readTsPcr(map.data + offset, pid, base, discontinuity)) {
            continue;
        }
        // Follow one PCR stream; a stream with several programs has one per program
        if (_pcrPid < 0) {
            _pcrPid = pid;
        } else if (pid != _pcrPid) {
            continue;
        }
        if (discontinuity) {
            _lagMeter.reset();
        }
        _behindMs.store(_lagMeter.add(static_cast<uint32_t>(base & 0xFFFFFFFFu), 90000, nowMs), std::memory_order_relaxed);
    }
    gst_buffer_unmap(buf, &map);
}

void GstVideoReceiver::_scheduleReconnect(const char *reason)
{
    // Always tear down — even when autoReconnect is off we still want a clean stop.
    // stop() bumps _reconnectEpoch, so any prior singleShot lambda becomes a no-op.
    _stop(true);

    if (!_autoReconnect) {
        qCDebug(GstVideoReceiverLog) << "Auto-reconnect disabled — not retrying after" << reason;
        return;
    }

    if (_uri.isEmpty()) {
        return;
    }

    // Snapshot on the worker thread — where start() last wrote _timeout and where _uri reads
    // are already sequenced — so the GUI-thread lambdas below don't read racy members.
    const uint32_t reconnectTimeout = (_timeout != 0) ? _timeout : 8;
    const QString uri = _uri;
    const bool fixedPace = _isWhep;

    // Schedule on the GUI thread (QTimer::singleShot requires its receiver's thread). Worker
    // is the only caller today, but route through invokeMethod so a future direct GUI-thread
    // call (e.g. user-initiated retry) stays correct.
    QMetaObject::invokeMethod(this, [this, reason, reconnectTimeout, uri, fixedPace]() {
        const int next = std::min(_reconnectAttempts.load(std::memory_order_relaxed) + 1, 30);
        _reconnectAttempts.store(next, std::memory_order_relaxed);
        // 1s → 2s → 4s → 8s → 16s, capped at 30s. Capping bounds worst-case "vehicle in flight,
        // RF down for 5 min" recovery; lower than typical RTSP server keepalive (60s).
        // WebRTC: every 2 s; each attempt is one HTTP request to the stream server.
        const int delaySec = fixedPace ? kWhepReconnectSec : std::min(1 << std::min(next - 1, 5), 30);
        const quint64 epoch = _reconnectEpoch.load(std::memory_order_relaxed);
        const int attempts = next;
        qCInfo(GstVideoReceiverLog) << "Scheduling reconnect #" << attempts
                                    << "in" << delaySec << "s after" << reason << uri;
        QTimer::singleShot(delaySec * 1000, this, [this, epoch, attempts, reconnectTimeout, uri]() {
            if (epoch != _reconnectEpoch.load(std::memory_order_relaxed)) return;  // superseded by stop()
            // _pipeline is mutated by the worker under _pipelineMutex; a bare deref here (GUI
            // thread) races teardown, so probe liveness through the mutex-guarded accessor.
            GstElement *livePipeline = _acquirePipelineRef();
            const bool pipelineUp = (livePipeline != nullptr);
            if (livePipeline) gst_object_unref(livePipeline);
            if (uri.isEmpty() || pipelineUp) return;  // pipeline already came back
            qCInfo(GstVideoReceiverLog) << "Reconnecting (attempt" << attempts << ")" << uri;
            start(reconnectTimeout);
        });
    }, Qt::QueuedConnection);
}

void GstVideoReceiver::_noteLoginRefused()
{
    if (_uri != _loginRefusedUri) {
        _loginRefusedUri = _uri;
        _loginRefusals.store(0, std::memory_order_relaxed);
    }
    const int refusals = _loginRefusals.load(std::memory_order_relaxed) + 1;
    _loginRefusals.store(refusals, std::memory_order_relaxed);
    const int last = static_cast<int>(kLoginRetrySec.size()) - 1;
    const int waitSec = kLoginRetrySec[static_cast<size_t>(std::min(refusals - 1, last))];
    _loginRetryAtMs = QDateTime::currentMSecsSinceEpoch() + (static_cast<qint64>(waitSec) * 1000);

    const QUrl url(_uri);
    qCWarning(GstVideoReceiverLog) << "Camera refused the login of" << url.toDisplayString(QUrl::RemoveUserInfo)
                                   << "- next attempt in" << waitSec << "s";
    // Once per outage: the refusals that follow are the same problem
    if (refusals == 1) {
        emit loginRefused(url.host());
    }
}

void GstVideoReceiver::dumpPipelineGraph(const QString &tag)
{
    _worker->dispatch([this, tag]() {
        GstElement *pipelineRef = _acquirePipelineRef();
        if (!pipelineRef) {
            qCDebug(GstVideoReceiverLog) << "dumpPipelineGraph: pipeline not running";
            return;
        }
        const QByteArray tagUtf8 = tag.toUtf8();
        GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(pipelineRef), GST_DEBUG_GRAPH_SHOW_ALL, tagUtf8.constData());
        const QString dotPath = GStreamer::writePipelineDot(pipelineRef, tagUtf8.constData());
        if (!dotPath.isEmpty()) {
            qCInfo(GstVideoReceiverLog) << "Pipeline graph saved to" << dotPath;
        }
        gst_object_unref(pipelineRef);
    });
}

void GstVideoReceiver::_handleEOS()
{
    if (!_pipeline) {
        return;
    }

    if (_endOfStream) {
        stop();
    } else if (_decoding && _removingDecoder) {
        _shutdownDecodingBranch();
    } else if (_recording && _removingRecorder) {
        _shutdownRecordingBranch();
    } /*else {
        qCWarning(GstVideoReceiverLog) << "Unexpected EOS!";
        stop();
    }*/
}

GstElement *GstVideoReceiver::_makeDecoder()
{
    GstElement *decoder = gst_element_factory_make("decodebin3", nullptr);
    if (!decoder) {
        qCCritical(GstVideoReceiverLog) << "gst_element_factory_make('decodebin3') failed";
    }
    return decoder;
}

GstElement* GstVideoReceiver::_makeFileSink(const QString& videoFile, FILE_FORMAT format, const GstCaps* inputCaps)
{
    GstElement *fileSink = nullptr;
    GstElement *splitmux = nullptr;
    GstElement* parser = nullptr;
    GstElement *bin = nullptr;
    GstPad *videopad = nullptr;
    GstPad* parserSrcPad = nullptr;
    GstPad* parserSinkPad = nullptr;
    GstPad *ghostpad = nullptr;

    do {
        if (!isValidFileFormat(format)) {
            qCCritical(GstVideoReceiverLog) << "Unsupported file format";
            break;
        }

        const char* parserFactory = recordingParserFactory(inputCaps);
        if (parserFactory) {
            parser = gst_element_factory_make(parserFactory, nullptr);
            if (!parser) {
                qCCritical(GstVideoReceiverLog) << "gst_element_factory_make() failed for" << parserFactory;
                break;
            }
            g_object_set(parser, "config-interval", -1, nullptr);
        }

        // splitmuxsink owns its own muxer + filesink internally, handles request-pad
        // lifetime, and finalizes asynchronously so EOS no longer wedges the worker
        // thread (replaces the manual qtmux/matroskamux+filesink combo + "stuck muxer"
        // bounded-wait in stop()). max-size-time=0 keeps single-file behaviour.
        splitmux = gst_element_factory_make("splitmuxsink", nullptr);
        if (!splitmux) {
            qCCritical(GstVideoReceiverLog) << "gst_element_factory_make('splitmuxsink') failed";
            break;
        }

        g_object_set(splitmux,
                     "location", qPrintable(videoFile),
                     "muxer-factory", _kFileMux[format],
                     "max-size-time", G_GUINT64_CONSTANT(0),
                     "max-size-bytes", G_GUINT64_CONSTANT(0),
                     "async-finalize", TRUE,
                     // Surface "splitmuxsink-fragment-closed" element messages on the pipeline bus so
                     // stop() can wait on the precise per-fragment finalize signal instead of EOS
                     // (gstsplitmuxsink.c:send_fragment_opened_closed_msg posts this per fragment,
                     // including the final fragment torn down on EOS).
                     "message-forward", TRUE,
                     nullptr);

        // Crash-safe MP4/MOV: faststart writes moov up-front; reserved-moov-update-period
        // refreshes the moov on a 1 s cadence so an abrupt kill still leaves a playable file.
        // matroskamux is naturally streamable; skip the GstStructure dance.
        if (format == FILE_FORMAT_MP4 || format == FILE_FORMAT_MOV) {
            GstStructure *muxerProps = gst_structure_new("properties",
                "faststart", G_TYPE_BOOLEAN, TRUE,
                "reserved-moov-update-period", G_TYPE_UINT64, G_GUINT64_CONSTANT(1000000000),
                nullptr);
            g_object_set(splitmux, "muxer-properties", muxerProps, nullptr);
            gst_structure_free(muxerProps);
        }

        bin = gst_bin_new("sinkbin");
        if (!bin) {
            qCCritical(GstVideoReceiverLog) << "gst_bin_new('sinkbin') failed";
            break;
        }

        // splitmuxsink's video sink pad is a request pad — request once during construction
        // and ghost it as "sink" so the existing recorderValve→fileSink link works unchanged.
        // request_pad_simple (1.20+) does the pad-template lookup internally.
        videopad = gst_element_request_pad_simple(splitmux, "video");
        if (!videopad) {
            qCCritical(GstVideoReceiverLog) << "gst_element_request_pad_simple(splitmuxsink, video) failed";
            break;
        }

        GstElement* binParser = nullptr;
        if (parser) {
            if (!gst_bin_add(GST_BIN(bin), parser)) {
                qCCritical(GstVideoReceiverLog) << "gst_bin_add(parser) failed";
                break;
            }
            binParser = parser;
            parser = nullptr;  // bin now owns it
        }

        if (!gst_bin_add(GST_BIN(bin), splitmux)) {
            qCCritical(GstVideoReceiverLog) << "gst_bin_add(splitmuxsink) failed";
            break;
        }
        splitmux = nullptr;  // bin now owns it

        GstPad* ghostTarget = videopad;
        if (binParser) {
            parserSrcPad = gst_element_get_static_pad(binParser, "src");
            parserSinkPad = gst_element_get_static_pad(binParser, "sink");
            if (!parserSrcPad || !parserSinkPad) {
                qCCritical(GstVideoReceiverLog) << "gst_element_get_static_pad(parser) failed";
                break;
            }

            const GstPadLinkReturn linkResult = gst_pad_link(parserSrcPad, videopad);
            if (linkResult != GST_PAD_LINK_OK) {
                qCCritical(GstVideoReceiverLog)
                    << "Failed to link parser and splitmuxsink:" << gst_pad_link_get_name(linkResult);
                break;
            }
            ghostTarget = parserSinkPad;
        }

        ghostpad = gst_ghost_pad_new("sink", ghostTarget);
        if (!ghostpad) {
            qCCritical(GstVideoReceiverLog) << "gst_ghost_pad_new() failed";
            break;
        }

        if (!gst_element_add_pad(bin, ghostpad)) {
            qCCritical(GstVideoReceiverLog) << "gst_element_add_pad(ghost) failed";
            break;
        }
        ghostpad = nullptr;  // bin now owns it

        fileSink = bin;
        bin = nullptr;
    } while(0);

    gst_clear_object(&ghostpad);
    gst_clear_object(&parserSinkPad);
    gst_clear_object(&parserSrcPad);
    // No release_request_pad: on success splitmux is already NULL (owned by bin), and on failure the
    // bin/splitmux unref below finalizes splitmuxsink, which reclaims its "video" request pad itself.
    gst_clear_object(&videopad);
    gst_clear_object(&splitmux);
    gst_clear_object(&parser);
    gst_clear_object(&bin);
    return fileSink;
}

void GstVideoReceiver::_onNewSourcePad(GstPad *pad)
{
    // FIXME: check for caps - if this is not video stream (and preferably - one of these which we have to support) then simply skip it
    if (!gst_element_link(_source, _tee)) {
        qCCritical(GstVideoReceiverLog) << "Unable to link source";
        return;
    }

    if (!_streaming) {
        _streaming = true;
        qCDebug(GstVideoReceiverLog) << "Streaming started" << _uri;
        emit streamingChanged(_streaming);
    }

    _eosProbeId = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, _eosProbe, this, nullptr);
    if (_eosProbeId != 0) {
        // Hold a ref so _shutdownDecodingBranch can remove the probe even after _decoder is gone.
        _eosProbePad = GST_PAD_CAST(gst_object_ref(pad));
    }
    if (!_videoSink) {
        return;
    }

    GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-with-new-source-pad");

    _ensureVideoSinkInPipeline();

    if (!_addDecoder(_decoderValve)) {
        qCCritical(GstVideoReceiverLog) << "_addDecoder() failed";
        _shutdownDecodingBranch();
        return;
    }

    _openDecoderValve();

    qCDebug(GstVideoReceiverLog) << "Decoding started" << _uri;
}

void GstVideoReceiver::_logDecodebin3SelectedCodec(GstElement *decodebin3)
{
    GValue value = G_VALUE_INIT;
    GstIterator *iter = gst_bin_iterate_elements(GST_BIN(decodebin3));
    GstElement *child;

    while (gst_iterator_next(iter, &value) == GST_ITERATOR_OK) {
        child = GST_ELEMENT(g_value_get_object(&value));
        GstElementFactory *factory = gst_element_get_factory(child);

        if (factory) {
            gboolean is_decoder = gst_element_factory_list_is_type(factory, GST_ELEMENT_FACTORY_TYPE_DECODER);
            if (is_decoder) {
                const gchar *decoderKlass = gst_element_factory_get_klass(factory);
                GstPluginFeature *feature = GST_PLUGIN_FEATURE(factory);
                const gchar *featureName = gst_plugin_feature_get_name(feature);
                const guint rank = gst_plugin_feature_get_rank(feature);
                bool isHardwareDecoder = GStreamer::isHardwareDecoderFactory(factory);

                QString pluginName = featureName;
                GstPlugin *plugin = gst_plugin_feature_get_plugin(feature);
                if (plugin) {
                    pluginName = gst_plugin_get_name(plugin);
                    gst_object_unref(plugin);
                }
                qCDebug(GstVideoReceiverLog) << "Decodebin3 selected codec:rank -" << pluginName << "/" << featureName << "-" << decoderKlass << (isHardwareDecoder ? "(HW)" : "(SW)") << ":" << rank;

                const QString newName = QString::fromUtf8(featureName);
                bool nameChanged = false;
                {
                    QMutexLocker locker(&_decoderNameMutex);
                    if (newName != _decoderName) {
                        _decoderName = newName;
                        nameChanged = true;
                    }
                }
                if (nameChanged) {
                    emit decoderStatsChanged();
                }

                _configureDecoder(child);
            }
        }
        g_value_reset(&value);
    }
    g_value_unset(&value);
    gst_iterator_free(iter);
}

void GstVideoReceiver::_onDecoderElementAdded(gpointer bin, gpointer subBin, GstElement* element, gpointer data)
{
    Q_UNUSED(bin);
    Q_UNUSED(subBin);

    GstElementFactory* const factory = element ? gst_element_get_factory(element) : nullptr;
    if (data && factory && gst_element_factory_list_is_type(factory, GST_ELEMENT_FACTORY_TYPE_DECODER)) {
        static_cast<GstVideoReceiver*>(data)->_configureDecoder(element);
    }
}

void GstVideoReceiver::_configureDecoder(GstElement* decoder)
{
    GstElementFactory* const factory = gst_element_get_factory(decoder);
    const gchar* const featureName = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "decoder";

    // Disable QoS on the internal decoder to prevent cascading
    // frame drops on live streams.  The videodecoder base class
    // aggressively advances earliest_time after the first late
    // frame, causing all subsequent frames to be dropped.
    g_object_set(decoder, "qos", FALSE, nullptr);
    qCDebug(GstVideoReceiverLog) << "Disabled QoS on internal decoder" << featureName;

    // Software decoders can drop damaged frames instead of showing them; the picture then
    // waits for the next intact key frame rather than flashing blocks or grey.
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(decoder), "output-corrupt")) {
        g_object_set(decoder, "output-corrupt", _activeTuning.showDamagedFrames ? TRUE : FALSE, nullptr);
        qCDebug(GstVideoReceiverLog) << "Damaged frames" << (_activeTuning.showDamagedFrames ? "shown" : "dropped")
                                     << "by" << featureName;
    }

    // NX: the H.264 decoders built on GstH264Decoder (D3D11, D3D12, NVDEC, VA) put a frame out as soon as it is
    // decoded only while they take the stream for live and its SPS limits the reordering. Otherwise they hold frames
    // until their picture buffer is full: up to 16 frames, about a second at 15 fps, and that delay never drains.
    // Cameras send no B-frames, so the frames can go out at once ("flexible": picture order count steps of up to 2
    // are taken as in order).
    if (setByNick(G_OBJECT(decoder), "compliance", "flexible")) {
        qCWarning(GstVideoReceiverLog) << "Decoder" << featureName << "puts frames out as soon as they are decoded";
    }

    // NX: the software decoder (avdec, FFmpeg) picks its threading when it opens, by asking upstream whether the
    // stream is live. Taken for live, it decodes with slice threads; otherwise with frame threads, one frame of
    // delay per thread (up to 16, about a second at 15 fps) and strict reordering. It opens again on every caps
    // change, so one answer of "not live" left the picture that far behind for good. Fixed to the live choice.
    const bool sliceThreads = setByNick(G_OBJECT(decoder), "thread-type", "slice");
    const bool normalCompliance = setByNick(G_OBJECT(decoder), "std-compliance", "normal");
    if (sliceThreads || normalCompliance) {
        qCWarning(GstVideoReceiverLog) << "Decoder" << featureName << "decodes without frame delay (slice threads)";
    }
}

void GstVideoReceiver::_onNewDecoderPad(GstPad *pad)
{
    qCDebug(GstVideoReceiverLog) << "_onNewDecoderPad" << _uri;

    GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-with-new-decoder-pad");

    // We should now know what codec decodebin3 selected.
    _logDecodebin3SelectedCodec(_decoder);

    if (!_addVideoSink(pad)) {
        qCCritical(GstVideoReceiverLog) << "_addVideoSink() failed";
    }
}

bool GstVideoReceiver::_addDecoder(GstElement *src)
{
    _decoder = _makeDecoder();
    if (!_decoder) {
        qCCritical(GstVideoReceiverLog) << "_makeDecoder() failed";
        return false;
    }

    (void) gst_object_ref(_decoder);
    // Configured as decodebin3 adds it, before it sees the stream, and again whenever it swaps decoders
    if (GST_IS_BIN(_decoder)) {
        (void) g_signal_connect(_decoder, "deep-element-added", G_CALLBACK(_onDecoderElementAdded), this);
    }

    (void) gst_bin_add(GST_BIN(_pipeline), _decoder);
    (void) gst_element_sync_state_with_parent(_decoder);

    GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-with-decoder");

    if (!gst_element_link(src, _decoder)) {
        qCCritical(GstVideoReceiverLog) << "Unable to link decoder";
        gst_element_set_state(_decoder, GST_STATE_NULL);
        (void) gst_element_get_state(_decoder, nullptr, nullptr, GST_CLOCK_TIME_NONE);
        (void) gst_bin_remove(GST_BIN(_pipeline), _decoder);
        gst_clear_object(&_decoder);
        return false;
    }

    GstPad *srcPad = nullptr;
    (void) gst_element_foreach_src_pad(_decoder, grabFirstSrcPad, &srcPad);

    if (srcPad) {
        _onNewDecoderPad(srcPad);
    } else {
        (void) g_signal_connect(_decoder, "pad-added", G_CALLBACK(_onNewPad), this);
    }

    gst_clear_object(&srcPad);
    return true;
}

void GstVideoReceiver::_ensureVideoSinkInPipeline()
{
    if (!_videoSink || !_pipeline) {
        return;
    }

    GstObject *parent = gst_element_get_parent(_videoSink);
    if (parent) {
        gst_object_unref(parent);
        return;
    }

    // NX: a live camera is shown as it is decoded by default. Lining frames up by the camera's time stamps lets the
    // picture fall further behind for as long as the camera's clock runs fast of this computer's (1 % is 36 s an
    // hour), and nothing drains that. When the setting asks for it anyway, frames more than 50 ms late are dropped
    // and QoS events go upstream. Smoothing also lets the sink wait for each frame's turn, but on a delay that
    // follows the recent arrivals (_paceFrame), and a frame that comes after its turn is shown, not dropped.
    GstElement* shown = innerBaseSink(_videoSink);
    if (shown) {
        // The sink outlives this pipeline: clear a smoothing delay a previous one left
        g_object_set(shown, "ts-offset", static_cast<gint64>(0), NULL);
    }
    const bool pace = _paces() && shown;
    const gboolean sync = (_syncsToClock() || pace) ? TRUE : FALSE;
    g_object_set(_videoSink, "sync", sync, "qos", _syncsToClock() ? TRUE : FALSE, NULL);
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(_videoSink), "max-lateness")) {
        g_object_set(_videoSink, "max-lateness", pace ? static_cast<gint64>(-1) : static_cast<gint64>(50 * GST_MSECOND),
                     NULL);
    }
    _setPaceSink(pace ? shown : nullptr);
    gst_clear_object(&shown);

    (void) gst_object_ref(_videoSink);
    (void) gst_bin_add(GST_BIN(_pipeline), _videoSink);

    // PAUSED (not READY) triggers downstream caps negotiation before source data arrives.
    (void) gst_element_set_state(_videoSink, GST_STATE_PAUSED);
}

bool GstVideoReceiver::_addVideoSink(GstPad *pad)
{
    GstCaps *caps = gst_pad_query_caps(pad, nullptr);

    _ensureVideoSinkInPipeline();

    GstPad *sinkPad = gst_element_get_static_pad(_videoSink, "sink");
    GstPadLinkReturn linkRet = sinkPad ? gst_pad_link(pad, sinkPad) : GST_PAD_LINK_WRONG_HIERARCHY;
    if (linkRet != GST_PAD_LINK_OK) {
        qCCritical(GstVideoReceiverLog) << "Unable to link decoder pad to video sink, result:" << linkRet;

        // _ensureVideoSinkInPipeline() added it before linking; detach for the next retry.
        GstObject *parent = gst_element_get_parent(_videoSink);
        if (parent) {
            (void) gst_element_set_state(_videoSink, GST_STATE_NULL);
            (void) gst_element_get_state(_videoSink, nullptr, nullptr, GST_CLOCK_TIME_NONE);
            (void) gst_bin_remove(GST_BIN(_pipeline), _videoSink);
            gst_clear_object(&parent);
        }

        gst_clear_object(&sinkPad);
        gst_clear_caps(&caps);
        return false;
    }
    gst_clear_object(&sinkPad);

    (void) gst_element_sync_state_with_parent(_videoSink);

    GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-with-videosink");

    // Determine video size. Errors here are non-fatal.
    QSize videoSize;
    do {
        if (!_decoderValve) {
            qCCritical(GstVideoReceiverLog) << "Unable to determine video size - _decoderValve is NULL" << _uri;
            break;
        }

        GstPad *valveSrcPad = gst_element_get_static_pad(_decoderValve, "src");
        if (!valveSrcPad) {
            qCCritical(GstVideoReceiverLog) << "gst_element_get_static_pad() failed";
            break;
        }

        GstCaps *valveSrcPadCaps = gst_pad_query_caps(valveSrcPad, nullptr);
        if (!valveSrcPadCaps) {
            qCCritical(GstVideoReceiverLog) << "gst_pad_query_caps() failed";
            gst_clear_object(&valveSrcPad);
            break;
        }

        const GstStructure *structure = gst_caps_get_structure(valveSrcPadCaps, 0);
        if (!structure) {
            qCCritical(GstVideoReceiverLog) << "Unable to determine video size - structure is NULL" << _uri;
            gst_clear_object(&valveSrcPad);
            break;
        }

        gint width = 0;
        gint height = 0;
        (void) gst_structure_get_int(structure, "width", &width);
        (void) gst_structure_get_int(structure, "height", &height);

        // Anamorphic streams (for example 704x576 with a 16/11 pixel aspect ratio) are meant to be shown as
        // 16:9, so the size reported to the UI is the display size: width * PAR / height.
        gint parNum = 1;
        gint parDen = 1;
        if (gst_structure_get_fraction(structure, "pixel-aspect-ratio", &parNum, &parDen) && parNum > 0 && parDen > 0
            && parNum != parDen && width > 0) {
            width = static_cast<gint>(qRound(static_cast<double>(width) * parNum / parDen));
        }

        // Swap W×H for 90°/270° streams so QML AR is computed on display dimensions.
        gint orientation = 0;
        if (gst_structure_get_int(structure, "video-orientation", &orientation)
            && (orientation == GST_VIDEO_ORIENTATION_90R
                || orientation == GST_VIDEO_ORIENTATION_90L
                || orientation == GST_VIDEO_ORIENTATION_UL_LR
                || orientation == GST_VIDEO_ORIENTATION_UR_LL)) {
            videoSize.setWidth(height);
            videoSize.setHeight(width);
        } else {
            videoSize.setWidth(width);
            videoSize.setHeight(height);
        }

        gst_clear_caps(&valveSrcPadCaps);
        gst_clear_object(&valveSrcPad);
    } while (false);
    emit videoSizeChanged(videoSize);

    gst_clear_caps(&caps);
    return true;
}

void GstVideoReceiver::_noteTeeFrame(GstPad* pad, const GstBuffer* buffer)
{
    _noteFrameArrival(buffer);
    _paceFrame(pad, buffer);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    _lastSourceFrameTime.store(QDateTime::currentSecsSinceEpoch(), std::memory_order_relaxed);
    _lastSourceFrameMs.store(nowMs, std::memory_order_relaxed);
    qint64 noFirstFrame = 0;
    (void) _firstSourceFrameMs.compare_exchange_strong(noFirstFrame, nowMs, std::memory_order_relaxed);
    // Successful frame arrival: drop the reconnect backoff so the next failure starts at 1 s,
    // not minutes-into-the-curve. This probe runs on the streaming thread while the backoff
    // increment runs on the GUI thread; post the reset there too so all mutation of
    // _reconnectAttempts is single-threaded and the increment can't clobber the reset.
    if (_reconnectAttempts.load(std::memory_order_relaxed) != 0) {
        QMetaObject::invokeMethod(
            this, [this]() { _reconnectAttempts.store(0, std::memory_order_relaxed); }, Qt::QueuedConnection);
    }
    // NX: the login is accepted again, so a later refusal starts the waits from the beginning
    if (_loginRefusals.load(std::memory_order_relaxed) != 0) {
        _worker->dispatch([this]() {
            _loginRefusals.store(0, std::memory_order_relaxed);
            _loginRefusedUri.clear();
        });
    }
    const quint64 sourceFrames = _sourceFrameCount.fetch_add(1, std::memory_order_relaxed) + 1;

    // Source quality counters for the periodic "Source flow" line: gaps and damaged data coming out
    // of the demuxer show up here, before the decoder has a chance to hide or amplify them.
    if (buffer) {
        const GstBufferFlags flags = static_cast<GstBufferFlags>(GST_BUFFER_FLAGS(buffer));
        if (flags & GST_BUFFER_FLAG_DISCONT) {
            _flowDiscont.fetch_add(1, std::memory_order_relaxed);
        }
        if (flags & GST_BUFFER_FLAG_CORRUPTED) {
            _flowCorrupted.fetch_add(1, std::memory_order_relaxed);
        }
        if (!(flags & GST_BUFFER_FLAG_DELTA_UNIT)) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            const qint64 lastMs = _lastKeyframeMs.exchange(nowMs, std::memory_order_relaxed);
            _flowKeyframes.fetch_add(1, std::memory_order_relaxed);
            if (lastMs != 0 && (nowMs - lastMs) > _flowMaxKeyGapMs.load(std::memory_order_relaxed)) {
                _flowMaxKeyGapMs.store(static_cast<int>(nowMs - lastMs), std::memory_order_relaxed);
            }
        }
    }

    if (sourceFrames == 1) {
        qCInfo(GstVideoReceiverLog).noquote() << "Source receiving frames (tee):" << _uri;
    } else if ((sourceFrames % 300) == 0) {
        qCDebug(GstVideoReceiverLog).noquote()
            << "Source flow: teeFrames=" << sourceFrames << "decoding=" << _decoding
            << "keyFrames=" << _flowKeyframes.exchange(0, std::memory_order_relaxed)
            << "maxKeyGapMs=" << _flowMaxKeyGapMs.exchange(0, std::memory_order_relaxed)
            << "discont=" << _flowDiscont.exchange(0, std::memory_order_relaxed)
            << "corrupted=" << _flowCorrupted.exchange(0, std::memory_order_relaxed) << _uri;
    }
}

void GstVideoReceiver::_noteVideoSinkFrame()
{
    _lastVideoFrameTime.store(QDateTime::currentSecsSinceEpoch(), std::memory_order_relaxed);
    if (!_decoding) {
        _decoding = true;
        qCDebug(GstVideoReceiverLog) << "Decoding started";
        emit decodingChanged(_decoding);
    }
}

void GstVideoReceiver::_setPaceSink(GstElement* sink)
{
    QMutexLocker locker(&_paceMutex);
    if (sink) {
        (void) gst_object_ref(sink);
    }
    gst_clear_object(&_paceSink);
    _paceSink = sink;
    _pacer = FramePacer(static_cast<qint64>(_activeTuning.smoothingMs) * GST_MSECOND);
    _paceOffsetSet = false;
    _pacePrevPts = GST_CLOCK_TIME_NONE;
    _pacePrevArrivalUs = 0;
    _paceDelayMs.store(-1, std::memory_order_relaxed);
}

void GstVideoReceiver::_paceFrame(GstPad* pad, const GstBuffer* buffer)
{
    if (!pad || !buffer || !GST_BUFFER_PTS_IS_VALID(buffer)) {
        return;
    }
    QMutexLocker locker(&_paceMutex);
    if (!_paceSink) {
        return;
    }

    // How long after its time stamp the frame reached the tee, on the pipeline's running time: measured before the
    // decoder, so the sink's own waiting does not feed back into it
    GstClock* const clock = gst_element_get_clock(_paceSink);
    GstEvent* const segmentEvent = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
    std::optional<qint64> lateNs;
    if (clock && segmentEvent) {
        const GstSegment* segment = nullptr;
        gst_event_parse_segment(segmentEvent, &segment);
        const GstClockTime running = gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
        const GstClockTime base = gst_element_get_base_time(_paceSink);
        const GstClockTime now = gst_clock_get_time(clock);
        if (GST_CLOCK_TIME_IS_VALID(running) && GST_CLOCK_TIME_IS_VALID(base) && (now >= base)) {
            lateNs = GST_CLOCK_DIFF(running, now - base);
        }
    }
    if (segmentEvent) {
        gst_event_unref(segmentEvent);
    }
    if (clock) {
        gst_object_unref(clock);
    }
    if (!lateNs) {
        return;
    }

    // NX: a frame far off the delay starts the measuring again, and the frames meanwhile are shown as they come.
    // What made it so (the time stamps or the arrival) goes to the log, at most every 10 s.
    const GstClockTime pts = GST_BUFFER_PTS(buffer);
    const qint64 arrivalUs = g_get_monotonic_time();
    if (_pacer.paced() && (std::llabs(*lateNs - _pacer.delayNs()) > FramePacer::kRestartNs)) {
        _paceRestarts++;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if ((nowMs - _paceRestartLoggedMs) >= 10000) {
            const qint64 ptsStepMs = GST_CLOCK_TIME_IS_VALID(_pacePrevPts)
                                         ? (GST_CLOCK_DIFF(_pacePrevPts, pts) / static_cast<GstClockTimeDiff>(GST_MSECOND))
                                         : 0;
            qCWarning(GstVideoReceiverLog).noquote()
                << QStringLiteral("Smoothing of %1 measures again: frame %2 ms after its time stamp, held %3 ms; "
                                  "the previous frame %4 ms; time stamp step %5 ms, arrival step %6 ms; "
                                  "%7 restart(s) since the last line")
                       .arg(name())
                       .arg(*lateNs / static_cast<qint64>(GST_MSECOND))
                       .arg(_pacer.delayNs() / static_cast<qint64>(GST_MSECOND))
                       .arg(_pacePrevLateNs / static_cast<qint64>(GST_MSECOND))
                       .arg(ptsStepMs)
                       .arg(_pacePrevArrivalUs ? ((arrivalUs - _pacePrevArrivalUs) / 1000) : 0)
                       .arg(_paceRestarts);
            _paceRestartLoggedMs = nowMs;
            _paceRestarts = 0;
        }
    }
    _pacePrevPts = pts;
    _pacePrevLateNs = *lateNs;
    _pacePrevArrivalUs = arrivalUs;

    // The sink shows a frame at its running time plus the latency plus ts-offset
    const std::optional<qint64> delayNs = _pacer.add(*lateNs);
    const qint64 latencyNs = static_cast<qint64>(gst_base_sink_get_latency(GST_BASE_SINK(_paceSink)));
    const qint64 offsetNs = delayNs ? (*delayNs - latencyNs) : -(latencyNs + kShowAtOnceNs);
    if (!_paceOffsetSet || (std::llabs(offsetNs - _paceOffsetNs) >= static_cast<qint64>(GST_MSECOND))) {
        g_object_set(_paceSink, "ts-offset", static_cast<gint64>(offsetNs), NULL);
        _paceOffsetNs = offsetNs;
        _paceOffsetSet = true;
    }
    _paceDelayMs.store(delayNs ? (*delayNs / static_cast<qint64>(GST_MSECOND)) : -1, std::memory_order_relaxed);
}

void GstVideoReceiver::_noteFrameArrival(const GstBuffer* buffer)
{
    if (!buffer || !GST_BUFFER_PTS_IS_VALID(buffer)) {
        return;
    }
    QMutexLocker locker(&_timingMutex);
    _timing.teeFrames++;
    _arrivals[_arrivalNext] = FrameArrival{GST_BUFFER_PTS(buffer), g_get_monotonic_time()};
    _arrivalNext = (_arrivalNext + 1) % kArrivalSlots;
}

void GstVideoReceiver::_noteFrameAtSink(GstPad* pad, const GstBuffer* buffer)
{
    if (!pad || !buffer || !GST_BUFFER_PTS_IS_VALID(buffer)) {
        return;
    }
    const GstClockTime pts = GST_BUFFER_PTS(buffer);
    const qint64 nowUs = g_get_monotonic_time();

    // The frame's running time against the pipeline's: below zero the frame is early, above it late. The sink, when
    // it syncs, shows the frame at its running time plus the pipeline latency.
    bool haveClock = false;
    qint64 clockMs = 0;
    if (GstElement* const sink = gst_pad_get_parent_element(pad)) {
        GstClock* const clock = gst_element_get_clock(sink);
        GstEvent* const segmentEvent = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
        if (clock && segmentEvent) {
            const GstSegment* segment = nullptr;
            gst_event_parse_segment(segmentEvent, &segment);
            const GstClockTime running = gst_segment_to_running_time(segment, GST_FORMAT_TIME, pts);
            const GstClockTime now = gst_clock_get_time(clock);
            const GstClockTime base = gst_element_get_base_time(sink);
            if (GST_CLOCK_TIME_IS_VALID(running) && GST_CLOCK_TIME_IS_VALID(base) && (now >= base)) {
                clockMs = GST_CLOCK_DIFF(running, now - base) / static_cast<GstClockTimeDiff>(GST_MSECOND);
                haveClock = true;
            }
        }
        if (segmentEvent) {
            gst_event_unref(segmentEvent);
        }
        if (clock) {
            gst_object_unref(clock);
        }
        gst_object_unref(sink);
    }

    QMutexLocker locker(&_timingMutex);
    TimingWindow& window = _timing;
    window.frames++;
    if (haveClock) {
        const bool first = (window.clocked == 0);
        window.clocked++;
        window.clockSumMs += clockMs;
        window.clockMinMs = first ? clockMs : std::min(window.clockMinMs, clockMs);
        window.clockMaxMs = first ? clockMs : std::max(window.clockMaxMs, clockMs);
    }
    // Newest first: the frame has usually just left the decoder
    for (size_t i = 1; i <= kArrivalSlots; i++) {
        const FrameArrival& arrival = _arrivals[(_arrivalNext + kArrivalSlots - i) % kArrivalSlots];
        if (arrival.pts == pts) {
            const qint64 inNxMs = (nowUs - arrival.us) / 1000;
            window.matched++;
            window.inNxSumMs += inNxMs;
            window.inNxMaxMs = std::max(window.inNxMaxMs, inNxMs);
            break;
        }
    }
}

void GstVideoReceiver::_logVideoTiming()
{
    static constexpr qint64 kTimingLogMs = 5000;

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (_timingLoggedMs == 0) {
        _timingLoggedMs = nowMs;
        return;
    }
    const qint64 elapsedMs = nowMs - _timingLoggedMs;
    if (elapsedMs < kTimingLogMs) {
        return;
    }
    _timingLoggedMs = nowMs;

    TimingWindow window;
    {
        QMutexLocker locker(&_timingMutex);
        window = _timing;
        _timing = TimingWindow();
    }
    if (!_pipeline || !_videoSink || ((window.frames == 0) && (window.teeFrames == 0))) {
        return;
    }

    gboolean sync = FALSE;
    g_object_get(_videoSink, "sync", &sync, nullptr);
    GstClockTime latency = 0;
    GstQuery* const query = gst_query_new_latency();
    if (gst_element_query(_pipeline, query)) {
        gst_query_parse_latency(query, nullptr, &latency, nullptr);
    }
    gst_query_unref(query);
    const qint64 latencyMs = GST_CLOCK_TIME_IS_VALID(latency) ? static_cast<qint64>(latency / GST_MSECOND) : 0;

    // Frames the GUI thread did not get to: only the newest one waits for it
    quint64 replaced = 0;
    if (GST_IS_BIN(_videoSink)) {
        GstIterator* const it = gst_bin_iterate_all_by_element_factory_name(GST_BIN(_videoSink), "qgcqvideosink");
        GValue item = G_VALUE_INIT;
        if (it && (gst_iterator_next(it, &item) == GST_ITERATOR_OK)) {
            g_object_get(g_value_get_object(&item), "frames-replaced", &replaced, nullptr);
            g_value_unset(&item);
        }
        if (it) {
            gst_iterator_free(it);
        }
    }
    const quint64 replacedNow = (replaced >= _timingReplacedSeen) ? (replaced - _timingReplacedSeen) : replaced;
    _timingReplacedSeen = replaced;

    // Where frames wait between the tee and the sink: in the queue in front of the decoder, or in the decoder
    guint queuedFrames = 0;
    if (_decoderQueue) {
        g_object_get(_decoderQueue, "current-level-buffers", &queuedFrames, nullptr);
    }
    qint64 decoderLatencyMs = -1;
    if (_decoder && GST_IS_BIN(_decoder)) {
        GstIterator* const it = gst_bin_iterate_elements(GST_BIN(_decoder));
        GValue item = G_VALUE_INIT;
        while (it && (gst_iterator_next(it, &item) == GST_ITERATOR_OK)) {
            GstElement* const child = GST_ELEMENT(g_value_get_object(&item));
            if (GST_IS_VIDEO_DECODER(child)) {
                GstClockTime min = 0;
                gst_video_decoder_get_latency(GST_VIDEO_DECODER(child), &min, nullptr);
                decoderLatencyMs = GST_CLOCK_TIME_IS_VALID(min) ? static_cast<qint64>(min / GST_MSECOND) : -1;
            }
            g_value_reset(&item);
        }
        g_value_unset(&item);
        if (it) {
            gst_iterator_free(it);
        }
    }

    // Frames that reached the tee but not the decoder: the gate holds the picture until a key frame
    const int gateDropped = _gateDroppedWindow.exchange(0, std::memory_order_relaxed);
    const qint64 clockAvgMs = (window.clocked > 0) ? (window.clockSumMs / window.clocked) : 0;
    const qint64 inNxAvgMs = (window.matched > 0) ? (window.inNxSumMs / window.matched) : -1;
    const double fps = static_cast<double>(window.frames) * 1000.0 / static_cast<double>(elapsedMs);

    // NX: frames normally spend a frame or less inside NX. Held longer, for two windows in a row, the stream is caught
    // up like one that fell behind live (_checkCatchUp)
    const qint64 frameMs = (fps > 0.0) ? static_cast<qint64>(1000.0 / fps) : 0;
    // Smoothing holds frames up to its maximum on purpose, and the frames behind one wait meanwhile
    const qint64 insideLimitMs =
        std::max<qint64>(kInsideLimitMs, 3 * frameMs) + (_paces() ? _activeTuning.smoothingMs : 0);
    _insideHeldMs = inNxAvgMs;
    _insideBehindWindows = (inNxAvgMs > insideLimitMs) ? (_insideBehindWindows + 1) : 0;
    // A syncing sink holds each frame until its running time plus the latency; while smoothing, plus the delay
    // FramePacer chose instead (none while it still measures)
    const qint64 paceDelayMs = _paceDelayMs.load(std::memory_order_relaxed);
    const bool pacing = sync && _paces();
    const qint64 holdUntilMs = pacing ? std::max<qint64>(0, paceDelayMs) : latencyMs;
    const qint64 screenAvgMs =
        (inNxAvgMs < 0) ? -1 : (inNxAvgMs + (sync ? std::max<qint64>(0, holdUntilMs - clockAvgMs) : 0));
    QString syncText = sync ? QStringLiteral("on") : QStringLiteral("off");
    if (pacing) {
        syncText = (paceDelayMs < 0) ? QStringLiteral("smoothing (measuring)")
                                     : QStringLiteral("smoothing to %1 ms after the time stamp").arg(paceDelayMs);
    }
    const QString label = QStringLiteral("%1 %2").arg(name(), QUrl(_uri).toDisplayString(QUrl::RemoveUserInfo));
    // The label goes in on its own: an address may hold "%" escapes, which arg() would take for placeholders
    qCWarning(GstVideoReceiverLog).noquote()
        << QStringLiteral("Video timing %1:").arg(label)
        << QStringLiteral("%1 fps (tee %2 fps, %3 dropped waiting for a key frame);")
               .arg(fps, 0, 'f', 1)
               .arg(static_cast<double>(window.teeFrames) * 1000.0 / static_cast<double>(elapsedMs), 0, 'f', 1)
               .arg(gateDropped)
        << QStringLiteral(
               "tee->screen avg %1 ms (tee->sink avg %2, max %3 ms); frame time vs clock avg %4 ms "
               "(%5..%6); sync %7, latency %8 ms; frames the GUI skipped %9; decoder queue %10 frames, "
               "decoder latency %11 ms")
               .arg(screenAvgMs)
               .arg(inNxAvgMs)
               .arg(window.inNxMaxMs)
               .arg(clockAvgMs)
               .arg(window.clockMinMs)
               .arg(window.clockMaxMs)
               .arg(syncText)
               .arg(latencyMs)
               .arg(replacedNow)
               .arg(queuedFrames)
               .arg(decoderLatencyMs);
}

void GstVideoReceiver::_noteEndOfStream()
{
    _endOfStream = true;
}

bool GstVideoReceiver::_unlinkBranch(GstElement *from)
{
    GstPad *src = gst_element_get_static_pad(from, "src");
    if (!src) {
        qCCritical(GstVideoReceiverLog) << "gst_element_get_static_pad() failed";
        return false;
    }

    GstPad *sink = gst_pad_get_peer(src);
    if (!sink) {
        gst_clear_object(&src);
        qCCritical(GstVideoReceiverLog) << "gst_pad_get_peer() failed";
        return false;
    }

    if (!gst_pad_unlink(src, sink)) {
        gst_clear_object(&src);
        gst_clear_object(&sink);
        qCCritical(GstVideoReceiverLog) << "gst_pad_unlink() failed";
        return false;
    }

    gst_clear_object(&src);

    // Send EOS at the beginning of the branch
    const gboolean ret = gst_pad_send_event(sink, gst_event_new_eos());

    gst_clear_object(&sink);

    if (!ret) {
        qCCritical(GstVideoReceiverLog) << "Branch EOS was NOT sent";
        return false;
    }

    qCDebug(GstVideoReceiverLog) << "Branch EOS was sent";

    return true;
}

void GstVideoReceiver::_shutdownDecodingBranch()
{
    if (_decoder) {
        GstObject *parent = gst_element_get_parent(_decoder);
        if (parent) {
            (void) gst_bin_remove(GST_BIN(_pipeline), _decoder);
            (void) gst_element_set_state(_decoder, GST_STATE_NULL);
            (void) gst_element_get_state(_decoder, nullptr, nullptr, GST_CLOCK_TIME_NONE);
            gst_clear_object(&parent);
        }

        gst_clear_object(&_decoder);
    }

    if (_videoSinkProbeId != 0 && _videoSink) {
        GstPad *sinkpad = gst_element_get_static_pad(_videoSink, "sink");
        if (sinkpad) {
            gst_pad_remove_probe(sinkpad, _videoSinkProbeId);
            gst_clear_object(&sinkpad);
        }
    }
    _videoSinkProbeId = 0;

    if (_eosProbeId != 0 && _eosProbePad) {
        // Probe was installed on the source pad in _onNewSourcePad; remove from that exact pad — not from _decoder, which may already be cleared above.
        gst_pad_remove_probe(_eosProbePad, _eosProbeId);
    }
    _eosProbeId = 0;
    gst_clear_object(&_eosProbePad);

    _lastVideoFrameTime = 0;

    _setPaceSink(nullptr);
    if (_videoSink) {
        GstObject *parent = gst_element_get_parent(_videoSink);
        if (parent) {
            (void) gst_bin_remove(GST_BIN(_pipeline), _videoSink);
            (void) gst_element_set_state(_videoSink, GST_STATE_NULL);
            (void) gst_element_get_state(_videoSink, nullptr, nullptr, GST_CLOCK_TIME_NONE);
            gst_clear_object(&parent);
        }
        gst_clear_object(&_videoSink);
    }

    _removingDecoder = false;

    if (_decoding) {
        _decoding = false;
        qCDebug(GstVideoReceiverLog) << "Decoding stopped";
        emit decodingChanged(_decoding);
    }

    GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-decoding-stopped");
}

void GstVideoReceiver::_shutdownRecordingBranch()
{
    if (_keyframeWatchId != 0 && _recorderValve) {
        GstPad *probepad = gst_element_get_static_pad(_recorderValve, "src");
        if (probepad) {
            gst_pad_remove_probe(probepad, _keyframeWatchId);
            gst_clear_object(&probepad);
        }
        _keyframeWatchId = 0;
    }

    gst_bin_remove(GST_BIN(_pipeline), _fileSink);
    gst_element_set_state(_fileSink, GST_STATE_NULL);
    (void) gst_element_get_state(_fileSink, nullptr, nullptr, GST_CLOCK_TIME_NONE);
    gst_clear_object(&_fileSink);

    _removingRecorder = false;

    if (_recording) {
        _recording = false;
        qCDebug(GstVideoReceiverLog) << "Recording stopped";
        emit recordingChanged(_recording);
    }

    if (_recordingStopRequested) {
        _recordingStopRequested = false;
        emit onStopRecordingComplete(STATUS_OK);
    }

    GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-recording-stopped");
}

bool GstVideoReceiver::_needDispatch()
{
    return _worker->needDispatch();
}

GstElement *GstVideoReceiver::_acquirePipelineRef() const
{
    QMutexLocker lock(&_pipelineMutex);
    if (!_pipeline) return nullptr;
    return GST_ELEMENT(gst_object_ref(_pipeline));
}

gboolean GstVideoReceiver::_onBusMessage(GstBus * /* bus */, GstMessage *msg, gpointer data)
{
    if (!msg || !data) {
        qCCritical(GstVideoReceiverLog) << "Invalid parameters in _onBusMessage: msg=" << msg << "data=" << data;
        return TRUE;
    }

    GstVideoReceiver *pThis = static_cast<GstVideoReceiver*>(data);

    if (GST_MESSAGE_TYPE(msg) != GST_MESSAGE_ERROR) {
        HwBuffers::dispatchBusMessage(msg);
    }

    switch (GST_MESSAGE_TYPE(msg)) {
    case GST_MESSAGE_ERROR: {
        gchar *debug = nullptr;
        GError *error = nullptr;
        gst_message_parse_error(msg, &error, &debug);

        // A camera audio problem (unsupported codec, no sound device) only silences the audio.
        if (GStreamer::SourceFactory::isInAudioBranch(GST_MESSAGE_SRC(msg))) {
            qCWarning(GstVideoReceiverLog).noquote() << "Camera audio disabled:" << describeError(msg, error, debug);
            g_clear_error(&error);
            g_clear_pointer(&debug, g_free);
            break;
        }

        const bool recoverableH265PaciError = isRecoverableH265PaciError(msg, error, debug);
        const bool loginRefused = isLoginRefusal(msg, error, debug);
        if (recoverableH265PaciError) {
            qCWarning(GstVideoReceiverLog)
                << "Ignoring unsupported H.265 RTP PACI packet from rtph265depay:" << (error ? error->message : "");
        } else {
            qCCritical(GstVideoReceiverLog).noquote() << "GStreamer error from" << describeError(msg, error, debug);
        }
        g_clear_error(&error);
        g_clear_pointer(&debug, g_free);

        if (recoverableH265PaciError) {
            break;
        }

#ifdef QGC_GST_WHEP
        if (pThis->_isWhep) {
            GStreamer::traceWhepAfterError();
        }
#endif

        HwBuffers::dispatchBusMessage(msg);

        if (GstElement *pipelineRef = pThis->_acquirePipelineRef()) {
            // Native dump path (no-op without GST_DEBUG_DUMP_DOT_DIR) plus an unconditional
            // CacheLocation fallback so field-bug-report bundles include pipeline topology.
            GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(pipelineRef), GST_DEBUG_GRAPH_SHOW_ALL, "pipeline-error");
            const QString dotPath = GStreamer::writePipelineDot(pipelineRef, "pipeline-error");
            if (!dotPath.isEmpty()) {
                qCInfo(GstVideoReceiverLog) << "Pipeline graph saved to" << dotPath;
            }
            gst_object_unref(pipelineRef);
        }

        // GPU-side ERROR handling (cached-device drop) runs in HwBuffers::dispatchBusMessage above.
        // _scheduleReconnect calls stop() then queues a backoff retry if autoReconnect is on.
        pThis->_worker->dispatch([pThis, loginRefused]() {
            qCDebug(GstVideoReceiverLog) << "Stopping because of error";
            if (loginRefused) {
                pThis->_noteLoginRefused();
            }
            pThis->_scheduleReconnect("pipeline error");
        });
        break;
    }
    case GST_MESSAGE_WARNING: {
        // GStreamer posts WARNING for caps mismatches, decoder fallbacks, clock drift —
        // surfacing keeps these visible without escalating to STATUS_FAIL.
        gchar *debug = nullptr;
        GError *error = nullptr;
        gst_message_parse_warning(msg, &error, &debug);
        qCWarning(GstVideoReceiverLog) << "GStreamer warning:"
                                       << (error ? error->message : "(no message)")
                                       << "debug:" << (debug ? debug : "(none)");
        g_clear_error(&error);
        g_clear_pointer(&debug, g_free);
        break;
    }
    case GST_MESSAGE_EOS:
        pThis->_worker->dispatch([pThis]() {
            qCDebug(GstVideoReceiverLog) << "Received EOS";
            pThis->_handleEOS();
        });
        break;
    case GST_MESSAGE_STREAM_COLLECTION: {
        GstStreamCollection *collection = nullptr;
        gst_message_parse_stream_collection(msg, &collection);
        if (!collection) {
            break;
        }
        // SELECT_STREAMS keeps decodebin3 from instantiating audio decoder branches.
        GList *selectedIds = nullptr;
        const guint nStreams = gst_stream_collection_get_size(collection);
        for (guint i = 0; i < nStreams; ++i) {
            GstStream *stream = gst_stream_collection_get_stream(collection, i);
            const GstStreamType type = gst_stream_get_stream_type(stream);
            if (type & GST_STREAM_TYPE_VIDEO) {
                selectedIds = g_list_append(selectedIds,
                    g_strdup(gst_stream_get_stream_id(stream)));
            }
        }
        if (selectedIds) {
            GstEvent *event = gst_event_new_select_streams(selectedIds);
            gst_element_send_event(GST_ELEMENT(GST_MESSAGE_SRC(msg)), event);
            g_list_free_full(selectedIds, g_free);
        }
        gst_object_unref(collection);
        break;
    }
    case GST_MESSAGE_QOS: {
        guint64 processed = 0, dropped = 0;
        gst_message_parse_qos_stats(msg, nullptr, &processed, &dropped);

        gint64 jitter = 0;
        gdouble proportion = 0;
        gint quality = 0;
        gst_message_parse_qos_values(msg, &jitter, &proportion, &quality);

        pThis->_processedFrames.store(processed, std::memory_order_relaxed);
        pThis->_droppedFrames.store(dropped, std::memory_order_relaxed);
        pThis->_currentJitterNs.store(jitter, std::memory_order_relaxed);
        pThis->_qosProportion.store(proportion, std::memory_order_relaxed);
        pThis->_qosQuality.store(quality, std::memory_order_relaxed);
        // GstBaseSink can post QOS per dropped buffer; defer the emit to the 1 Hz
        // watchdog tick so QML isn't flooded from the streaming thread.
        pThis->_qosStatsDirty.store(true, std::memory_order_release);
        break;
    }
    case GST_MESSAGE_ELEMENT: {
        const GstStructure *structure = gst_message_get_structure(msg);
        if (structure && gst_structure_has_name(structure, "qgc-caps-info")) {
            gint w = 0, h = 0;
            const gchar *fmt = gst_structure_get_string(structure, "format");
            gst_structure_get_int(structure, "width", &w);
            gst_structure_get_int(structure, "height", &h);
            const QString format = QString::fromUtf8(fmt ? fmt : "");
            const QSize resolution(w, h);
            // src compared by address only on the GUI thread; never dereferenced (may be gone by then).
            void *src = GST_MESSAGE_SRC(msg);
            QMetaObject::invokeMethod(pThis, [pThis, format, resolution, src]() {
                for (auto *c : QGCQVideoSinkController::controllersOf(pThis)) {
                    if (static_cast<const void*>(c->element()) == src) {
                        c->updateNegotiation(format, resolution);
                    }
                }
            }, Qt::QueuedConnection);
            break;
        }
        if (!gst_structure_has_name(structure, "GstBinForwarded")) {
            break;
        }

        GstMessage *forward_msg = nullptr;
        gst_structure_get(structure, "message", GST_TYPE_MESSAGE, &forward_msg, NULL);
        if (!forward_msg) {
            break;
        }

        if (GST_MESSAGE_TYPE(forward_msg) == GST_MESSAGE_EOS) {
            pThis->_worker->dispatch([pThis]() {
                qCDebug(GstVideoReceiverLog) << "Received branch EOS";
                pThis->_handleEOS();
            });
        }

        gst_clear_message(&forward_msg);
        break;
    }
    case GST_MESSAGE_STATE_CHANGED: {
        GstElement *pipelineRef = pThis->_acquirePipelineRef();
        if (!pipelineRef) break;
        const bool fromPipeline = (GST_MESSAGE_SRC(msg) == GST_OBJECT(pipelineRef));
        if (!fromPipeline) {
            gst_object_unref(pipelineRef);
            break;
        }
        GstState oldState = GST_STATE_NULL, newState = GST_STATE_NULL;
        gst_message_parse_state_changed(msg, &oldState, &newState, nullptr);
        if (newState == GST_STATE_PLAYING && oldState != GST_STATE_PLAYING) {
            GstClockTime min = 0, max = 0;
            GstQuery *q = gst_query_new_latency();
            if (gst_element_query(pipelineRef, q)) {
                gboolean live = FALSE;
                gst_query_parse_latency(q, &live, &min, &max);
            }
            gst_query_unref(q);
            const QString decName = pThis->decoderName();
            qCDebug(GstVideoReceiverLog).noquote()
                << "Pipeline PLAYING:" << pThis->_uri
                << "decoder:" << (decName.isEmpty() ? QStringLiteral("(pending)") : decName)
                << "min-latency:" << (min / 1000000) << "ms"
                << "max-latency:" << (max / 1000000) << "ms";
        }
        gst_object_unref(pipelineRef);
        break;
    }
    case GST_MESSAGE_LATENCY:
        // NX: a decoder announces its output delay here (a full picture buffer is up to 16 frames)
        if (GST_IS_VIDEO_DECODER(GST_MESSAGE_SRC(msg))) {
            GstClockTime min = 0;
            gst_video_decoder_get_latency(GST_VIDEO_DECODER(GST_MESSAGE_SRC(msg)), &min, nullptr);
            qCWarning(GstVideoReceiverLog).noquote()
                << QStringLiteral("Decoder %1 latency now %2 ms")
                       .arg(QString::fromUtf8(GST_MESSAGE_SRC_NAME(msg)))
                       .arg(GST_CLOCK_TIME_IS_VALID(min) ? static_cast<qint64>(min / GST_MSECOND) : -1);
        }
        pThis->_worker->dispatch([pThis]() {
            GstElement* pipeline = pThis->_acquirePipelineRef();
            if (pipeline) {
                (void) gst_bin_recalculate_latency(GST_BIN(pipeline));
                gst_object_unref(pipeline);
            }
        });
        // Re-prime sink-side latency tracking after the pipeline recalculation (e.g. RTSP
        // jitter-buffer reconfigure). Controllers live on the GUI thread; hop there to query.
        QMetaObject::invokeMethod(pThis, [pThis]() {
            for (auto* c : QGCQVideoSinkController::controllersOf(pThis))
                c->refreshLatency();
        }, Qt::QueuedConnection);
        break;
    default:
        break;
    }

    return TRUE;
}

void GstVideoReceiver::_onNewPad(GstElement *element, GstPad *pad, gpointer data)
{
    GstVideoReceiver *self = static_cast<GstVideoReceiver*>(data);

    if (element == self->_source) {
        self->_onNewSourcePad(pad);
    } else if (element == self->_decoder) {
        self->_onNewDecoderPad(pad);
    } else {
        qCDebug(GstVideoReceiverLog) << "Unexpected call!";
    }
}

void GstVideoReceiver::_openDecoderValve()
{
    _decoderGateDropped.store(0, std::memory_order_relaxed);
    _decoderWaitsForKeyframe.store(true, std::memory_order_release);
    g_object_set(_decoderValve, "drop", FALSE, nullptr);
}

GstPadProbeReturn GstVideoReceiver::_decoderKeyframeGate(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    Q_UNUSED(pad);

    auto *self = static_cast<GstVideoReceiver *>(user_data);
    if (!self) {
        return GST_PAD_PROBE_OK;
    }

    GstBuffer *buf = gst_pad_probe_info_get_buffer(info);

    if (!self->_decoderWaitsForKeyframe.load(std::memory_order_acquire)) {
        // Running. After lost packets the source flags the next buffer as discontinuous or corrupted;
        // a decoder fed such frames draws grey or blocks. Hold the last good picture and wait for the
        // next key frame instead, unless damaged frames were asked for in the settings.
        if (buf && !self->_activeTuning.showDamagedFrames && !GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_HEADER) &&
            (GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_CORRUPTED) ||
             (GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DISCONT) && GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT)))) {
            self->_decoderGateDropped.store(1, std::memory_order_relaxed);
            self->_gateDroppedWindow.fetch_add(1, std::memory_order_relaxed);
            self->_decoderWaitsForKeyframe.store(true, std::memory_order_release);
            qCDebug(GstVideoReceiverLog) << "Packets were lost, holding the picture until the next key frame" << self->_uri;
            return GST_PAD_PROBE_DROP;
        }
        return GST_PAD_PROBE_OK;
    }

    if (!buf) {
        return GST_PAD_PROBE_OK;
    }

    // A key frame opens the gate, also one that carries the parameter sets and is therefore flagged as a header
    // too: h264parse puts them in front of every key frame of a WebRTC stream. Taken for parameter sets alone,
    // those let only the key frames through, one picture a second until the fallback below.
    if (!GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT)) {
        self->_decoderWaitsForKeyframe.store(false, std::memory_order_release);
        qCDebug(GstVideoReceiverLog) << "Decoder starts at a key frame after skipping"
                                     << self->_decoderGateDropped.load(std::memory_order_relaxed) << "frames"
                                     << self->_uri;
        return GST_PAD_PROBE_OK;
    }

    if (GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_HEADER)) {
        // Parameter sets on their own are needed to decode the key frame itself.
        return GST_PAD_PROBE_OK;
    }

    // A stream that never flags key frames is let through after a while rather than kept black.
    static constexpr int kMaxFramesWithoutKeyframe = 250;
    if (self->_decoderGateDropped.fetch_add(1, std::memory_order_relaxed) < kMaxFramesWithoutKeyframe) {
        self->_gateDroppedWindow.fetch_add(1, std::memory_order_relaxed);
        return GST_PAD_PROBE_DROP;
    }

    self->_decoderWaitsForKeyframe.store(false, std::memory_order_release);
    qCWarning(GstVideoReceiverLog) << "No key frame in" << kMaxFramesWithoutKeyframe
                                   << "frames; the decoder starts without one" << self->name();
    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn GstVideoReceiver::_teeProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    if (user_data) {
        GstVideoReceiver *pThis = static_cast<GstVideoReceiver*>(user_data);
        pThis->_noteTeeFrame(
            pad, GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER ? GST_PAD_PROBE_INFO_BUFFER(info) : nullptr);
    }

    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn GstVideoReceiver::_videoSinkProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{

    if (user_data) {
        GstVideoReceiver *pThis = static_cast<GstVideoReceiver*>(user_data);

        if (pThis->_resetVideoSink) {
            pThis->_resetVideoSink = false;

#if 0 // FIXME: this makes MPEG2-TS playing smooth but breaks RTSP
           gst_pad_send_event(pad, gst_event_new_flush_start());
           gst_pad_send_event(pad, gst_event_new_flush_stop(TRUE));

           GstBuffer* buf;

           if ((buf = gst_pad_probe_info_get_buffer(info)) != nullptr) {
               GstSegment* seg;

               if ((seg = gst_segment_new()) != nullptr) {
                   gst_segment_init(seg, GST_FORMAT_TIME);

                   seg->start = buf->pts;

                   gst_pad_send_event(pad, gst_event_new_segment(seg));

                   gst_segment_free(seg);
                   seg = nullptr;
               }

               gst_pad_set_offset(pad, -static_cast<gint64>(buf->pts));
           }
#endif
        }

        pThis->_noteVideoSinkFrame();
        pThis->_noteFrameAtSink(pad, gst_pad_probe_info_get_buffer(info));
    }

    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn GstVideoReceiver::_eosProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    Q_UNUSED(pad);
    Q_ASSERT(user_data);

    if (info) {
        const GstEvent *event = gst_pad_probe_info_get_event(info);
        if (GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
            GstVideoReceiver *pThis = static_cast<GstVideoReceiver*>(user_data);
            pThis->_noteEndOfStream();
        }
    }

    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn GstVideoReceiver::_keyframeWatch(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    if (!info || !user_data) {
        qCCritical(GstVideoReceiverLog) << "Invalid arguments";
        return GST_PAD_PROBE_DROP;
    }

    GstBuffer *buf = gst_pad_probe_info_get_buffer(info);
    if (GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT)) {
        // wait for a keyframe
        return GST_PAD_PROBE_DROP;
    }

    // set media file '0' offset to current timeline position - we don't want to touch other elements in the graph, except these which are downstream!
    gst_pad_set_offset(pad, -static_cast<gint64>(buf->pts));

    qCDebug(GstVideoReceiverLog) << "Got keyframe, stop dropping buffers";

    GstVideoReceiver *pThis = static_cast<GstVideoReceiver*>(user_data);
    emit pThis->recordingStarted(pThis->recordingOutput());

    return GST_PAD_PROBE_REMOVE;
}

GstVideoWorker::GstVideoWorker(QObject *parent)
    : QThread(parent)
{
    qCDebug(GstVideoReceiverLog) << this;
}

GstVideoWorker::~GstVideoWorker()
{
    qCDebug(GstVideoReceiverLog) << this;
}

bool GstVideoWorker::needDispatch() const
{
    return (QThread::currentThread() != this);
}

void GstVideoWorker::dispatch(Task task)
{
    QMutexLocker lock(&_taskQueueSync);
    _taskQueue.enqueue(task);
    _taskQueueUpdate.wakeOne();
}

void GstVideoWorker::shutdown()
{
    if (needDispatch()) {
        dispatch([this]() { _shutdown = true; });
        (void) QThread::wait(2000);
    } else {
        QThread::quit();
    }
}

void GstVideoWorker::run()
{
    while (!_shutdown) {
        _taskQueueSync.lock();

        while (_taskQueue.isEmpty()) {
            _taskQueueUpdate.wait(&_taskQueueSync);
        }

        const Task task = _taskQueue.dequeue();

        _taskQueueSync.unlock();

        task();
    }
}
