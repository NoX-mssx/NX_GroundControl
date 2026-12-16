#pragma once

#include <atomic>

#include <QtCore/QMutex>
#include <QtCore/QQueue>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtCore/QWaitCondition>

#include <glib.h>
#include <gst/gstelement.h>
#include <gst/gstpad.h>

#include "FramePacer.h"
#include "StreamLagMeter.h"
#include "VideoReceiver.h"

typedef std::function<void()> Task;

/*===========================================================================*/

class GstVideoWorker : public QThread
{
    Q_OBJECT

public:
    explicit GstVideoWorker(QObject *parent = nullptr);
    ~GstVideoWorker();
    bool needDispatch() const;
    void dispatch(Task task);
    void shutdown();

private:
    void run() final;

    QWaitCondition _taskQueueUpdate;
    QMutex _taskQueueSync;
    QQueue<Task> _taskQueue;
    bool _shutdown = false;
};

/*===========================================================================*/

typedef struct _GstElement GstElement;

class GStreamerTest;

class GstVideoReceiver : public VideoReceiver
{
    Q_OBJECT
    Q_PROPERTY(QString decoderName       READ decoderName       NOTIFY decoderStatsChanged)
    Q_PROPERTY(quint64 processedFrames   READ processedFrames   NOTIFY decoderStatsChanged)
    Q_PROPERTY(quint64 droppedFrames     READ droppedFrames     NOTIFY decoderStatsChanged)
    Q_PROPERTY(qint64  currentJitterNs   READ currentJitterNs   NOTIFY decoderStatsChanged)
    Q_PROPERTY(double  qosProportion     READ qosProportion     NOTIFY decoderStatsChanged)
    Q_PROPERTY(int     qosQuality        READ qosQuality        NOTIFY decoderStatsChanged)

public:
    explicit GstVideoReceiver(QObject *parent = nullptr);
    ~GstVideoReceiver();

    QString decoderName()     const { QMutexLocker locker(&_decoderNameMutex); return _decoderName; }
    quint64 processedFrames() const { return _processedFrames.load(std::memory_order_relaxed); }
    quint64 droppedFrames()   const { return _droppedFrames.load(std::memory_order_relaxed); }
    qint64  currentJitterNs() const { return _currentJitterNs.load(std::memory_order_relaxed); }
    double  qosProportion()   const { return _qosProportion.load(std::memory_order_relaxed); }
    int     qosQuality()      const { return _qosQuality.load(std::memory_order_relaxed); }

public slots:
    void start(uint32_t timeout) override;
    void stop() override;
    void startDecoding(void *sink) override;
    void stopDecoding() override;
    void startRecording(const QString &videoFile, FILE_FORMAT format) override;
    void stopRecording() override;
    void setAudioMuted(bool muted) override;
    void takeScreenshot(const QString &imageFile) override;

    /// Dump the current pipeline graph to GST_DEBUG_DUMP_DOT_DIR (if set) plus
    /// CacheLocation/qgc-pipeline-dot for field-bug-report bundles. No-op when
    /// the pipeline isn't running. Callable from QML for a debug menu.
    Q_INVOKABLE void dumpPipelineGraph(const QString &tag = QStringLiteral("manual"));

signals:
    void decoderStatsChanged();

private slots:
    void _watchdog();
    void _handleEOS();

private:
    friend class GStreamerTest;

    GstElement *_makeDecoder();
    static GstElement* _makeFileSink(const QString& videoFile, FILE_FORMAT format, const GstCaps* inputCaps);

    void _onNewSourcePad(GstPad *pad);
    void _onNewDecoderPad(GstPad *pad);
    bool _addDecoder(GstElement *src);
    void _ensureVideoSinkInPipeline();
    bool _addVideoSink(GstPad *pad);
    void _noteTeeFrame(GstPad* pad, const GstBuffer* buffer);
    void _noteVideoSinkFrame();
    void _noteEndOfStream();
    /// -Unlink the branch from the src pad
    /// -Send an EOS event at the beginning of that branch
    bool _unlinkBranch(GstElement *from);
    void _shutdownDecodingBranch();
    void _shutdownRecordingBranch();
    void _logDecodebin3SelectedCodec(GstElement *decodebin3);
    /// QoS, damaged frames and output delay of a decoder inside decodebin3 (any thread)
    void _configureDecoder(GstElement* decoder);
    /// decodebin3 "deep-element-added" (bin and sub-bin unused)
    static void _onDecoderElementAdded(gpointer bin, gpointer subBin, GstElement* element, gpointer data);

    bool _needDispatch();

    /// Stop the pipeline and queue a delayed restart with exponential backoff.
    /// `reason` is logged so reconnect storms are diagnosable. No-op when
    /// autoReconnect() is disabled.
    void _scheduleReconnect(const char *reason);
    /// stop(); @p toRetry for a teardown before trying again, which leaves a WebRTC outage running
    void _stop(bool toRetry);
    /// The camera refused the login of _uri (RTSP 401/403): the next start waits, longer with each refusal
    void _noteLoginRefused();

    /// Returns a strong ref to _pipeline (caller must gst_object_unref) or nullptr if torn down.
    /// Bus sync-message callbacks run on the streaming thread concurrent with stop() on the
    /// worker thread, so direct dereference of _pipeline races with gst_clear_object(&_pipeline).
    GstElement *_acquirePipelineRef() const;

    static gboolean _onBusMessage(GstBus *bus, GstMessage *message, gpointer user_data);
    static void _onNewPad(GstElement *element, GstPad *pad, gpointer data);
    static GstPadProbeReturn _teeProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data);
    static GstPadProbeReturn _videoSinkProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data);
    static GstPadProbeReturn _eosProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data);
    static GstPadProbeReturn _keyframeWatch(GstPad *pad, GstPadProbeInfo *info, gpointer user_data);
    static GstPadProbeReturn _decoderKeyframeGate(GstPad *pad, GstPadProbeInfo *info, gpointer user_data);
    /// Opens the decoder valve; the decoder then starts from the next key frame.
    void _openDecoderValve();
    /// Measures how far an RTSP or SRT source falls behind live (see StreamLagMeter), for catching up with it
    void _watchStreamLag(GstElement *source);
    static void _onRtspPad(GstElement *element, GstPad *pad, gpointer data);
    static GstPadProbeReturn _rtpLagProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data);
    static GstPadProbeReturn _tsLagProbe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data);
    /// Feeds the PCRs of an MPEG-TS buffer to _lagMeter (streaming thread)
    void _readTsLag(GstBuffer *buf);
    /// Reconnects a stream that stays behind live, which drops what waits upstream (worker thread)
    void _checkCatchUp();

    /// The video sink lines frames up by their time stamps: outside low latency mode, when the settings ask for it
    bool _syncsToClock() const { return (_buffer >= 0) && !_activeTuning.showImmediately; }

    /// Frames shown as they come are smoothed instead (FramePacer): outside low latency mode, without dropping late
    /// video, when the settings ask for it
    bool _paces() const
    {
        return (_buffer >= 0) && _activeTuning.showImmediately && (_activeTuning.smoothingMs > 0) &&
               !_activeTuning.dropLate;
    }

    /// The sink that waits for each frame's turn while smoothing, or none (worker thread)
    void _setPaceSink(GstElement* sink);
    /// Moves the smoothing sink's schedule by a compressed frame reaching the tee (streaming thread)
    void _paceFrame(GstPad* pad, const GstBuffer* buffer);

    /// Video timing, logged every 5 s (_logVideoTiming): when each compressed frame reached the tee, by PTS
    /// (streaming thread)
    void _noteFrameArrival(const GstBuffer* buffer);
    /// A decoded frame reaching the video sink: time since it reached the tee, and how far its time stamp is from
    /// the pipeline clock (streaming thread)
    void _noteFrameAtSink(GstPad* pad, const GstBuffer* buffer);
    /// Logs and resets the timing window every 5 s (worker thread)
    void _logVideoTiming();

    GstElement *_decoder = nullptr;
    Tuning _activeTuning;  ///< tuning() as it was when this pipeline started; only the worker thread touches it
    GstElement *_decoderValve = nullptr;
    GstElement* _decoderQueue = nullptr;  ///< Owned by _pipeline; its fill level goes into the video timing log
    GstElement *_fileSink = nullptr;
    GstElement *_pipeline = nullptr;
    mutable QMutex _pipelineMutex;  // serializes _pipeline mutation (worker) vs read in _onBusMessage (streaming thread)
    GstElement *_recorderValve = nullptr;
    GstElement *_source = nullptr;
    GstElement *_tee = nullptr;
    GstElement *_videoSink = nullptr;
    GstVideoWorker *_worker = nullptr;
    std::atomic<int> _reconnectAttempts = 0;     ///< Written on the streaming thread (_noteTeeFrame) and GUI thread (reconnect lambda); atomic.
    std::atomic<quint64> _reconnectEpoch = 0;    ///< Bumped on every stop() — pending singleShot lambdas check this before firing, replacing an explicit cancel/pending-flag pair.
    std::atomic<int> _loginRefusals = 0;         ///< Refused logins of _loginRefusedUri in a row; read on the streaming thread, written on the worker
    QString _loginRefusedUri;                    ///< Worker thread, as the two below
    qint64 _loginRetryAtMs = 0;                  ///< No start of _loginRefusedUri before this time
    bool _loginRetryPending = false;             ///< A start waits for _loginRetryAtMs
    std::atomic<quint64> _sourceFrameCount =
        0;  ///< Tee-probe frame tally (streaming thread); drives the source-side flow heartbeat log.
    bool _isWhep = false;                          ///< WebRTC from a WHEP server; set by start() on the worker thread
    std::atomic<qint64> _lastSourceFrameMs{0};     ///< Like _lastSourceFrameTime in ms, 0 until the first frame of this start
    std::atomic<qint64> _firstSourceFrameMs{0};    ///< First frame of this start in ms, 0 until it comes
    qint64 _whepStartMs = 0;                       ///< First watchdog tick of this start (worker thread)
    gulong _teeProbeId = 0;
    gulong _videoSinkProbeId = 0;
    gulong _eosProbeId = 0;
    GstPad *_eosProbePad = nullptr;  // ref-held: probe install pad, kept so removal targets the right pad regardless of _decoder lifecycle
    gulong _keyframeWatchId = 0;
    std::atomic<bool> _decoderWaitsForKeyframe{true};  ///< Set when the decoder valve opens; cleared by the first key frame
    std::atomic<int> _decoderGateDropped{0};            ///< Frames dropped while waiting for that key frame
    std::atomic<int> _gateDroppedWindow{0};             ///< Frames the gate dropped since the last timing line
    std::atomic<int> _flowKeyframes{0};                 ///< Source diagnostics, reset after every "Source flow" log line
    std::atomic<int> _flowMaxKeyGapMs{0};
    std::atomic<int> _flowDiscont{0};
    std::atomic<int> _flowCorrupted{0};
    std::atomic<qint64> _lastKeyframeMs{0};
    StreamLagMeter _lagMeter;                           ///< Streaming thread of the RTSP video pad or the SRT source pad
    std::atomic<int> _rtpClockRate{90000};
    int _pcrPid = -1;                                   ///< MPEG-TS PID whose PCR _lagMeter follows (SRT streaming thread)
    std::atomic<qint64> _behindMs{0};                   ///< How far the video is behind live, from _lagMeter
    int _behindTicks = 0;                               ///< Watchdog ticks in a row behind by more than catchUpMs
    bool _behindReported = false;                       ///< "Not catching up while recording" was logged for this lag
    QMutex _paceMutex;                                  ///< Guards the smoothing state below
    FramePacer _pacer;
    GstElement* _paceSink = nullptr;                    ///< Inner sink whose ts-offset sets the smoothing delay
    qint64 _paceOffsetNs = 0;                           ///< ts-offset last set on _paceSink
    GstClockTime _pacePrevPts = GST_CLOCK_TIME_NONE;    ///< The previous frame fed to the smoothing, for its log line
    qint64 _pacePrevLateNs = 0;
    qint64 _pacePrevArrivalUs = 0;
    int _paceRestarts = 0;                              ///< Restarts of the smoothing since its last log line
    qint64 _paceRestartLoggedMs = 0;
    bool _paceOffsetSet = false;
    std::atomic<qint64> _paceDelayMs{-1};               ///< Smoothing delay after the time stamp; -1 while measuring
    bool _recordingStopRequested = false;

    struct FrameArrival
    {
        GstClockTime pts = GST_CLOCK_TIME_NONE;
        qint64 us = 0;  ///< g_get_monotonic_time() at the tee
    };

    struct TimingWindow
    {
        qint64 frames = 0;      ///< frames at the sink
        qint64 teeFrames = 0;   ///< frames at the tee
        qint64 matched = 0;     ///< of them, found among _arrivals
        qint64 inNxSumMs = 0;   ///< tee -> sink
        qint64 inNxMaxMs = 0;
        qint64 clocked = 0;     ///< frames with a running time
        qint64 clockSumMs = 0;  ///< pipeline running time minus the frame's running time, at the sink
        qint64 clockMinMs = 0;
        qint64 clockMaxMs = 0;
    };

    QMutex _timingMutex;                          ///< _arrivals, _arrivalNext, _timing
    static constexpr size_t kArrivalSlots = 256;  ///< Enough for a full decoder queue
    FrameArrival _arrivals[kArrivalSlots]{};      ///< Last frames at the tee, a ring
    size_t _arrivalNext = 0;
    TimingWindow _timing;
    qint64 _timingLoggedMs = 0;        ///< worker thread
    static constexpr qint64 kInsideLimitMs = 500;  ///< Frames held inside NX longer than this are caught up
    qint64 _insideHeldMs = 0;                      ///< tee -> sink in the last timing window (worker thread)
    int _insideBehindWindows = 0;                  ///< Timing windows in a row above the limit (worker thread)
    quint64 _timingReplacedSeen = 0;   ///< "frames-replaced" of the video sink at the last log line

    mutable QMutex _decoderNameMutex;  // QString refcount isn't thread-safe across reader/writer threads
    QString _decoderName;
    std::atomic<quint64> _processedFrames{0};   // written on streaming thread (QOS), read on GUI
    std::atomic<quint64> _droppedFrames{0};
    std::atomic<qint64>  _currentJitterNs{0};
    std::atomic<double>  _qosProportion{1.0};
    std::atomic<int>     _qosQuality{1000000};
    std::atomic<bool>    _qosStatsDirty{false};  // set per QOS message (streaming thread), drained by _watchdog's 1 Hz emit

    static constexpr const char *_kFileMux[FILE_FORMAT_MAX + 1] = {
        "matroskamux",
        "qtmux",
        "mp4mux"
    };
};
