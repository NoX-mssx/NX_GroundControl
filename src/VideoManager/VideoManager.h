#pragma once

#include <atomic>
#include <chrono>

#include <QtCore/QFuture>
#include <QtCore/QHash>
#include <QtCore/QMutex>
#include <QtCore/QPromise>
#include <QtCore/QObject>
#include <QtCore/QSize>
#include <QtQmlIntegration/QtQmlIntegration>

#ifdef QGC_UNITTEST_BUILD
#include <functional>
#endif

class QQuickItem;
class QQuickWindow;
class SubtitleWriter;
class Vehicle;
class VideoReceiver;
class VideoSettings;

class VideoManager : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("")
    Q_MOC_INCLUDE("Vehicle.h")
    Q_MOC_INCLUDE(<QtQuick/QQuickItem>)

    /// Mutes the audio of every stream that has audio enabled
    Q_PROPERTY(bool     audioMuted              READ audioMuted             WRITE setAudioMuted NOTIFY audioMutedChanged)
    Q_PROPERTY(bool     autoStreamConfigured    READ autoStreamConfigured                       NOTIFY autoStreamConfiguredChanged)
    Q_PROPERTY(bool     decoding                READ decoding                                   NOTIFY decodingChanged)
    Q_PROPERTY(bool     fullScreen              READ fullScreen             WRITE setfullScreen NOTIFY fullScreenChanged)
    Q_PROPERTY(bool     hasThermal              READ hasThermal                                 NOTIFY decodingChanged)
    Q_PROPERTY(bool     hasVideo                READ hasVideo                                   NOTIFY hasVideoChanged)
    Q_PROPERTY(bool     isStreamSource          READ isStreamSource                             NOTIFY isStreamSourceChanged)
    Q_PROPERTY(bool     isUvc                   READ isUvc                                      NOTIFY isUvcChanged)
    Q_PROPERTY(bool     recording               READ recording                                  NOTIFY recordingChanged)
    Q_PROPERTY(bool     streaming               READ streaming                                  NOTIFY streamingChanged)
    Q_PROPERTY(double   aspectRatio             READ aspectRatio                                NOTIFY aspectRatioChanged)
    Q_PROPERTY(double   hfov                    READ hfov                                       NOTIFY aspectRatioChanged)
    Q_PROPERTY(double   thermalAspectRatio      READ thermalAspectRatio                         NOTIFY aspectRatioChanged)
    Q_PROPERTY(double   thermalHfov             READ thermalHfov                                NOTIFY aspectRatioChanged)
    Q_PROPERTY(QSize    videoSize               READ videoSize                                  NOTIFY videoSizeChanged)
    Q_PROPERTY(QString  imageFile               READ imageFile                                  NOTIFY imageFileChanged)
    Q_PROPERTY(QString  uvcVideoSourceID        READ uvcVideoSourceID                           NOTIFY uvcVideoSourceIDChanged)

    friend class VideoManagerInitTest;

public:
    explicit VideoManager(QObject *parent = nullptr);
    ~VideoManager();

    static VideoManager *instance();

    Q_INVOKABLE void grabImage(const QString &imageFile = QString());
    Q_INVOKABLE void startRecording(const QString &videoFile = QString());
    Q_INVOKABLE void startVideo();
    Q_INVOKABLE void stopRecording();
    Q_INVOKABLE void stopVideo();

    /// Sets the stream shown by an auxiliary video item (objectName "auxVideo<index + 1>") and whether
    /// its audio is played. An empty URI stops that stream.
    void setAuxiliaryVideo(int index, const QString &uri, bool audio);

    /// NX: the receiver whose picture is shown large (objectName of its video item: "videoContent" or
    /// "auxVideo<n>"). Recording state, decoding, size and aspect ratio follow it. The receivers keep their
    /// streams, so the main camera changes at once when its stream already plays in a small window.
    void setPrimaryStream(const QString &name);
    /// NX: the video item a receiver draws into, for moving it between the main view and the small windows
    Q_INVOKABLE QQuickItem *videoItem(const QString &name) const;

    /// Enables or disables audio playback of the main stream. Audio is selected when the stream
    /// connects, so a running stream only picks the change up on restart: pass @p restart = false
    /// when the caller is about to change the stream URL anyway.
    void setMainStreamAudio(bool enabled, bool restart);
    /// Connects the running streams of an address again: a setting of the connection itself changed
    void restartStream(const QString &uri);

    bool audioMuted() const { return _audioMuted; }
    void setAudioMuted(bool muted);

    void init(QQuickWindow *mainWindow);
    void startVideoBackendInit();
    bool waitForVideoBackendReady(std::chrono::milliseconds timeout = std::chrono::minutes(1));
    void cleanup();
    bool autoStreamConfigured() const;
    bool decoding() const { return _decoding; }
    bool fullScreen() const { return _fullScreen; }
    bool hasThermal() const;
    bool hasVideo() const;
    bool isStreamSource() const;
    bool isUvc() const;
    bool recording() const { return _recording; }
    bool streaming() const { return _streaming; }
    double aspectRatio() const;
    double hfov() const;
    double thermalAspectRatio() const;
    double thermalHfov() const;
    QSize videoSize() const { return _videoSize; }
    QString imageFile() const { return _imageFile; }
    QString uvcVideoSourceID() const { return _uvcVideoSourceID; }
    void setfullScreen(bool on);

signals:
    void audioMutedChanged();
    void aspectRatioChanged();
    void autoStreamConfiguredChanged();
    void decodingChanged();
    void fullScreenChanged();
    void hasVideoChanged();
    void imageFileChanged(const QString &filename);
    void isAutoStreamChanged();
    void isStreamSourceChanged();
    void isUvcChanged();
    void recordingChanged(bool recording);
    void recordingStarted(const QString &filename);
    void streamingChanged();
    /// NX: a camera refused the login of a video stream (VideoReceiver::loginRefused)
    void streamLoginRefused(const QString &host);
    void uvcVideoSourceIDChanged();
    void videoSizeChanged();

private slots:
    void _communicationLostChanged(bool communicationLost);
    void _setActiveVehicle(Vehicle *vehicle);
    void _videoSourceChanged();

private:
    enum class InitState : uint8_t {
        NotStarted,
        Pending,
        BackendReady,
        QmlReady,
        Running,
        Failed
    };

    void _initAfterQmlIsReady();
    void _onBackendInitComplete(bool success);
    void _createVideoReceivers();
    void _initVideoReceiver(VideoReceiver *receiver, QQuickWindow *window);
    bool _updateAutoStream(VideoReceiver *receiver);
    bool _updateUVC(VideoReceiver *receiver);
    bool _updateSettings(VideoReceiver *receiver);
    bool _updateVideoUri(VideoReceiver *receiver, const QString &uri);
    void _restartAllVideos();
    void _restartVideo(VideoReceiver *receiver);
    void _startReceiver(VideoReceiver *receiver);
    void _stopReceiver(VideoReceiver *receiver);
    static void _cleanupOldVideos();

    /// NX: whether @p receiver is the one shown large (see setPrimaryStream)
    bool _isPrimary(const VideoReceiver *receiver) const;

    /// NX: what each receiver last reported, to show the state of the one that becomes primary
    struct StreamState {
        bool streaming = false;
        bool decoding = false;
        bool recording = false;
        QSize videoSize;
    };
    QHash<const VideoReceiver *, StreamState> _streamStates;
    QString _primaryStream = QStringLiteral("videoContent");

    QList<VideoReceiver*> _videoReceivers;
    QHash<QString, QString> _auxiliaryUris;     ///< Requested URI per auxiliary receiver name
    QHash<QString, bool> _streamAudio;          ///< Requested audio playback per receiver name
    bool _audioMuted = false;
    SubtitleWriter *_subtitleWriter = nullptr;
    VideoSettings *_videoSettings = nullptr;
    QQuickWindow *_mainWindow = nullptr;
    Vehicle *_activeVehicle = nullptr;

    std::atomic<InitState> _initState = InitState::NotStarted;
    // Orders _backendInitFuture publication against cross-thread waiters.
    QMutex _initFutureMutex;
    QFuture<bool> _backendInitFuture;
    bool _initialized = false;
    bool _backendDisabledForTests = false;
    bool _fullScreen = false;

    QAtomicInteger<bool> _decoding = false;
    QAtomicInteger<bool> _recording = false;
    QAtomicInteger<bool> _streaming = false;
    QSize _videoSize;
    QString _imageFile;
    QString _uvcVideoSourceID;

#ifdef QGC_UNITTEST_BUILD
    std::function<void()> _createVideoReceiversForTest;
#endif
};
