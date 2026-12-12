#pragma once

#include <atomic>

#include <QtCore/QObject>
#include <QtCore/QSize>
#include <QtCore/QTimer>
#include <QtQmlIntegration/QtQmlIntegration>

class QGCVideoStreamInfo;
class QQuickItem;

class VideoReceiver : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("")
public:
    /// Backend-specific decoded-frame sink.
    using VideoSinkHandle = void *;

    explicit VideoReceiver(QObject *parent = nullptr)
        : QObject(parent)
    {}

    bool isThermal() const { return (_name == QStringLiteral("thermalVideo")); }
    /// Extra streams shown next to the main video; their URI is set directly rather than derived from settings.
    bool isAuxiliary() const { return _name.startsWith(QStringLiteral("auxVideo")); }
    bool isPrimary() const { return !isThermal() && !isAuxiliary(); }

    VideoSinkHandle sink() const { return _sink; }
    QQuickItem *widget() { return _widget; }
    QString name() const { return _name; }
    QString uri() const { return _uri; }
    bool started() const { return _started; }
    bool lowLatency() const { return _lowLatency; }
    int rtpJitterLatencyMs() const { return _rtpJitterLatencyMs; }
    bool autoReconnect() const { return _autoReconnect; }

    /// Stream behaviour chosen in the video settings; takes effect the next time the receiver starts.
    struct Tuning
    {
        int srtLatencyMs = 400;         ///< Buffer of an SRT source, unless its address sets latency=
        int webrtcLatencyMs = 150;      ///< Jitter buffer of a WebRTC (WHEP) source
        bool showImmediately = false;   ///< Do not line frames up by time stamp
        int smoothingMs = 0;            ///< Hold frames up to this long to show them evenly; 0: off
        bool rtspUdp = false;           ///< RTSP over UDP with TCP as fallback instead of TCP only
        bool showDamagedFrames = false; ///< Keep showing frames the decoder reports as damaged
        int catchUpMs = 0;              ///< Reconnect an RTSP or SRT stream that fell this far behind live; 0: never
        bool dropLate = false;          ///< Drop late RTP packets and all but the newest two frames waiting for the decoder
        bool operator==(const Tuning &) const = default;
    };
    const Tuning &tuning() const { return _tuning; }
    /// @return true when the tuning changed
    bool setTuning(const Tuning &tuning) { if (tuning == _tuning) { return false; } _tuning = tuning; return true; }
    bool audioEnabled() const { return _audioEnabled; }
    bool audioMuted() const { return _audioMuted; }
    QGCVideoStreamInfo *videoStreamInfo() { return _videoStreamInfo; }
    QString recordingOutput() const { return _recordingOutput; }

    virtual void setSink(VideoSinkHandle sink) { if (sink != _sink) { _sink = sink; emit sinkChanged(_sink); } }
    virtual void setWidget(QQuickItem *widget) { if (widget != _widget) { _widget = widget; emit widgetChanged(_widget); } }
    void setName(const QString &name) { if (name != _name) { _name = name; emit nameChanged(_name); } }
    void setUri(const QString &uri) { if (uri != _uri) { _uri = uri; emit uriChanged(_uri); } }
    void setStarted(bool started) { if (started != _started) { _started = started; emit startedChanged(_started); } }
    void setLowLatency(bool lowLatency) { if (lowLatency != _lowLatency) { _lowLatency = lowLatency; emit lowLatencyChanged(_lowLatency); } }
    void setRtpJitterLatencyMs(int ms) { if (ms != _rtpJitterLatencyMs) { _rtpJitterLatencyMs = ms; emit rtpJitterLatencyMsChanged(_rtpJitterLatencyMs); } }
    /// Whether the source's audio stream is played. Takes effect the next time the receiver starts.
    void setAudioEnabled(bool enabled) { _audioEnabled = enabled; }
    /// Mutes or unmutes audio, including on a running stream.
    virtual void setAudioMuted(bool muted) { _audioMuted = muted; }
    void setAutoReconnect(bool enabled) { if (enabled != _autoReconnect) { _autoReconnect = enabled; emit autoReconnectChanged(_autoReconnect); } }
    void setVideoStreamInfo(QGCVideoStreamInfo *videoStreamInfo) { if (videoStreamInfo != _videoStreamInfo) { _videoStreamInfo = videoStreamInfo; emit videoStreamInfoChanged(); } }

    // QMediaFormat::FileFormat
    enum FILE_FORMAT {
        FILE_FORMAT_MIN = 0,
        FILE_FORMAT_MKV = FILE_FORMAT_MIN,
        FILE_FORMAT_MOV,
        FILE_FORMAT_MP4,
        FILE_FORMAT_MAX = FILE_FORMAT_MP4
    };
    Q_ENUM(FILE_FORMAT)
    static bool isValidFileFormat(FILE_FORMAT format) { return ((format >= FILE_FORMAT_MIN) && (format <= FILE_FORMAT_MAX)); }

    enum STATUS {
        STATUS_MIN = 0,
        STATUS_OK = STATUS_MIN,
        STATUS_FAIL,
        STATUS_INVALID_STATE,
        STATUS_INVALID_URL,
        STATUS_NOT_IMPLEMENTED,
        STATUS_MAX = STATUS_NOT_IMPLEMENTED
    };
    Q_ENUM(STATUS)
    static bool isValidStatus(STATUS status) { return ((status >= STATUS_MIN) && (status <= STATUS_MAX)); }

signals:
    void timeout();
    void streamingChanged(bool active);
    void decodingChanged(bool active);
    void recordingChanged(bool active);
    void recordingStarted(const QString &filename);
    void videoSizeChanged(QSize size);
    /// NX: the camera refused the stream's login (wrong user name or password, or the account locked); the
    /// receiver now tries less often. Once per outage.
    void loginRefused(const QString &host);

    void sinkChanged(VideoSinkHandle sink);
    void nameChanged(const QString &name);
    void uriChanged(const QString &uri);
    void startedChanged(bool started);
    void lowLatencyChanged(bool lowLatency);
    void rtpJitterLatencyMsChanged(int ms);
    void autoReconnectChanged(bool enabled);
    void videoStreamInfoChanged();
    void widgetChanged(QQuickItem *widget);

    void onStartComplete(STATUS status);
    void onStopComplete(STATUS status);
    void onStartDecodingComplete(STATUS status);
    void onStopDecodingComplete(STATUS status);
    void onStartRecordingComplete(STATUS status);
    void onStopRecordingComplete(STATUS status);
    void onTakeScreenshotComplete(STATUS status);

public slots:
    virtual void start(uint32_t timeout) = 0;
    virtual void stop() = 0;
    virtual void startDecoding(VideoSinkHandle sink) = 0;
    virtual void stopDecoding() = 0;
    virtual void startRecording(const QString &videoFile, FILE_FORMAT format) = 0;
    virtual void stopRecording() = 0;
    virtual void takeScreenshot(const QString &imageFile) = 0;

protected:
    VideoSinkHandle _sink = nullptr;
    QQuickItem *_widget = nullptr;
    QGCVideoStreamInfo *_videoStreamInfo = nullptr;
    QString _name;
    QString _uri;
    bool _started = false;
    // Flipped on streaming threads, read cross-thread (e.g. tee probe logging).
    std::atomic<bool> _decoding = false;
    bool _recording = false;
    bool _streaming = false;
    bool _lowLatency = false;
    int _rtpJitterLatencyMs = 80;
    Tuning _tuning;
    // Written live on the GUI thread, read on the receiver worker thread.
    std::atomic<bool> _audioEnabled = false;
    std::atomic<bool> _audioMuted = false;
    std::atomic<bool> _autoReconnect = true;     ///< RTSP/UDP auto-reconnect with exponential backoff on watchdog/error.
    bool _resetVideoSink = false;
    bool _endOfStream = false;
    bool _removingDecoder = false;
    bool _removingRecorder = false;
    // buffer:
    //      -1 - disable buffer and video sync
    //      0 - default buffer length
    //      N - buffer length, ms
    int _buffer = 0;
    // Written on streaming threads (pad probes), read/written by the watchdog on the worker thread.
    std::atomic<qint64> _lastSourceFrameTime = 0;
    std::atomic<qint64> _lastVideoFrameTime = 0;
    int _statsTickCounter = 0;
    QTimer _watchdogTimer;
    uint32_t _timeout = 0;
    QString _recordingOutput;

    // bool _initialized = false;
    // bool _fullScreen = false;
    // QSize _videoSize;
    // QString _imageFile;
};
