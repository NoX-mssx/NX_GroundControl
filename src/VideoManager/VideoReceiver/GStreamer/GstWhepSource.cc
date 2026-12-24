#include "GstWhepSource.h"

#ifndef GST_USE_UNSTABLE_API
#define GST_USE_UNSTABLE_API
#endif
#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMetaEnum>
#include <QtCore/QMutex>
#include <QtCore/QTimer>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QSslCertificate>
#include <QtNetwork/QSslError>
#include <QtNetwork/QUdpSocket>
#include <atomic>
#include <functional>
#include <gst/gst.h>
#include <gst/sdp/sdp.h>
#include <gst/webrtc/webrtc.h>
#include <memory>

#include "QGCLoggingCategory.h"
#include "WebRtcTrust.h"
#include "WebRtcVideoStatus.h"

QGC_LOGGING_CATEGORY(GstWhepSourceLog, "Video.GStreamer.GstWhepSource")

namespace GStreamer::Whep {

namespace {

/// ICE gathering not finished by then: the offer goes with the candidates gathered so far
constexpr int kOfferFallbackMs = 2000;
/// The server answers an on-demand stream (HD) only once the camera stream runs, which takes 5–10 s
constexpr int kPostTimeoutMs = 20000;
constexpr int kDeleteTimeoutMs = 3000;
/// ICE "disconnected" that lasts this long ends the session; shorter ones are dropouts it rides out
constexpr int kDisconnectedGraceMs = 2000;
/// A connection lost within this long of being made is given until then to come back: the server may still be
/// bringing the stream up (HD on demand takes up to 10 s)
constexpr qint64 kSettleMs = 10000;
/// The selected candidate pair may not be in the stats at the moment of connecting: asked once more after this
constexpr int kPairRetryMs = 1000;
/// ICE connected but no video this long after: the session ends (normally the first packets come within a second)
constexpr int kNoMediaMs = static_cast<int>(kSettleMs);
/// ICE connected but the encrypted media connection (DTLS) not up this long after: the session ends and a new one is
/// made. DTLS comes within a second of ICE; in the field, sessions that missed that did not get it in 10 s either,
/// when the server gives up on them.
constexpr int kDtlsMs = 4000;
/// ICE on the routed address alone failed this many times in a row on a host: all addresses are offered there
constexpr int kRoutedIceFailures = 2;
constexpr int kStatsIntervalMs = 10000;

constexpr const char* kContextKey = "qgc-whep-context";

/// What the receiver may get from MediaMTX. Several H.264 profiles are offered because the server matches the
/// profile of the offer against its own (42e01f, as browsers offer); level-asymmetry-allowed takes any level.
/// H.265 last: a server whose stream is H.265 refuses an offer without it ("codecs not supported by client"),
/// and a server with H.264 answers H.264 as before.
constexpr const char* kVideoCaps =
    "application/x-rtp,media=video,encoding-name=H264,clock-rate=90000,payload=96,packetization-mode=(string)1,"
    "profile-level-id=(string)42e01f,level-asymmetry-allowed=(string)1,rtcp-fb-nack-pli=(boolean)true;"
    "application/x-rtp,media=video,encoding-name=H264,clock-rate=90000,payload=97,packetization-mode=(string)1,"
    "profile-level-id=(string)42001f,level-asymmetry-allowed=(string)1,rtcp-fb-nack-pli=(boolean)true;"
    "application/x-rtp,media=video,encoding-name=H264,clock-rate=90000,payload=98,packetization-mode=(string)1,"
    "profile-level-id=(string)4d001f,level-asymmetry-allowed=(string)1,rtcp-fb-nack-pli=(boolean)true;"
    "application/x-rtp,media=video,encoding-name=H264,clock-rate=90000,payload=99,packetization-mode=(string)1,"
    "profile-level-id=(string)640032,level-asymmetry-allowed=(string)1,rtcp-fb-nack-pli=(boolean)true;"
    "application/x-rtp,media=video,encoding-name=H265,clock-rate=90000,payload=100,rtcp-fb-nack-pli=(boolean)true";
/// G.711 from a Raspberry camera, Opus later; AAC cannot travel over WebRTC.
constexpr const char* kAudioCaps =
    "application/x-rtp,media=audio,encoding-name=OPUS,clock-rate=48000,payload=111,encoding-params=(string)2,"
    "minptime=(string)10,useinbandfec=(string)1;"
    "application/x-rtp,media=audio,encoding-name=PCMU,clock-rate=8000,payload=0;"
    "application/x-rtp,media=audio,encoding-name=PCMA,clock-rate=8000,payload=8";

/// Messages for the "!" of the drive screen
struct WhepText
{
    Q_DECLARE_TR_FUNCTIONS(WhepSource)
};

/// Shared by the element callbacks (GStreamer threads) and the session (GUI thread)
struct Shared
{
    explicit Shared(quint64 sessionId) : id(sessionId) {}

    const quint64 id;
    std::atomic_bool offerRequested{false};
    std::atomic_bool offerSent{false};
    /// RTP packets with the marker bit: one per video frame
    std::atomic<quint64> videoFrames{0};
    std::atomic<quint64> audioPackets{0};
};

/// qdata of the webrtcbin: the session closes once the element is gone
struct ElementContext
{
    std::shared_ptr<Shared> shared;
};

/// Video numbers of one get-stats answer; the counters run from the start of the session
struct StatsSample
{
    bool valid = false;
    quint64 bytesReceived = 0;
    quint64 packetsReceived = 0;
    quint64 lost = 0;   ///< given up by the jitter buffer
    quint64 late = 0;   ///< came after their playout time, dropped
    quint64 nacks = 0;  ///< retransmissions asked for
    quint64 pli = 0;    ///< key frames asked for
    double jitterMs = -1;
    QString path;       ///< protocol and server address the media comes from
    QString pair;       ///< selected candidate pair, "local ... <-> remote ...", empty when unknown
};

const char* iceStateName(int state)
{
    switch (state) {
        case GST_WEBRTC_ICE_CONNECTION_STATE_NEW:
            return "new";
        case GST_WEBRTC_ICE_CONNECTION_STATE_CHECKING:
            return "checking";
        case GST_WEBRTC_ICE_CONNECTION_STATE_CONNECTED:
            return "connected";
        case GST_WEBRTC_ICE_CONNECTION_STATE_COMPLETED:
            return "completed";
        case GST_WEBRTC_ICE_CONNECTION_STATE_FAILED:
            return "failed";
        case GST_WEBRTC_ICE_CONNECTION_STATE_DISCONNECTED:
            return "disconnected";
        case GST_WEBRTC_ICE_CONNECTION_STATE_CLOSED:
            return "closed";
        default:
            return "unknown";
    }
}

void postToGui(std::function<void()> fn)
{
    if (QCoreApplication* const app = QCoreApplication::instance()) {
        QMetaObject::invokeMethod(app, std::move(fn), Qt::QueuedConnection);
    }
}

/// The receiver stops on a pipeline error and starts the stream again
void postElementError(GstElement* element, const QString& message)
{
    GError* const error =
        g_error_new_literal(GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_OPEN_READ, message.toUtf8().constData());
    (void) gst_element_post_message(element, gst_message_new_error(GST_OBJECT(element), error, "WHEP"));
    g_error_free(error);
}

QString networkReason(QNetworkReply::NetworkError error)
{
    switch (error) {
        case QNetworkReply::ConnectionRefusedError:
            return WhepText::tr("connection refused");
        case QNetworkReply::HostNotFoundError:
            return WhepText::tr("address not found");
        case QNetworkReply::OperationCanceledError:
        case QNetworkReply::TimeoutError:
            return WhepText::tr("no answer");
        case QNetworkReply::UnknownNetworkError:
        case QNetworkReply::NetworkSessionFailedError:
            return WhepText::tr("no connection");
        default:
            return QString::fromLatin1(QMetaEnum::fromType<QNetworkReply::NetworkError>().valueToKey(error));
    }
}

#if QT_CONFIG(ssl)
/// What is wrong with the server's certificate, for the user: each kind once
QString certificateReason(const QList<QSslError>& errors)
{
    QStringList reasons;
    for (const QSslError& error : errors) {
        QString reason;
        switch (error.error()) {
            case QSslError::SelfSignedCertificate:
            case QSslError::SelfSignedCertificateInChain:
            case QSslError::UnableToGetLocalIssuerCertificate:
            case QSslError::UnableToVerifyFirstCertificate:
            case QSslError::CertificateUntrusted:
                reason = WhepText::tr("it is self-signed");
                break;
            case QSslError::HostNameMismatch:
                reason = WhepText::tr("it is for another address");
                break;
            case QSslError::CertificateExpired:
                reason = WhepText::tr("it has expired");
                break;
            case QSslError::CertificateNotYetValid:
                reason = WhepText::tr("it is not valid yet (check the clock)");
                break;
            default:
                reason = error.errorString();
                break;
        }
        if (!reasons.contains(reason)) {
            reasons.append(reason);
        }
    }
    return reasons.join(QStringLiteral(", "));
}
#endif

/// MediaMTX answers errors with {"status":"error","error":"..."}
QString serverMessage(const QByteArray& body)
{
    const QJsonObject object = QJsonDocument::fromJson(body).object();
    QString message = object.value(QStringLiteral("error")).toString();
    if (message.isEmpty()) {
        message = QString::fromUtf8(body).section(QLatin1Char('\n'), 0, 0).trimmed();
    }
    return message.left(120);
}

class Session;

QHash<quint64, Session*>& sessions()
{
    static QHash<quint64, Session*> s_sessions;
    return s_sessions;
}

/// Answered sessions in a row on a host that gave no picture with ICE on the routed address alone
QHash<QString, int>& routedIceFailures()
{
    static QHash<QString, int> s_failures;
    return s_failures;
}

QMutex& routedIceMutex()
{
    static QMutex s_mutex;
    return s_mutex;
}

bool useRoutedIce(const QString& host)
{
    QMutexLocker locker(&routedIceMutex());
    return routedIceFailures().value(host) < kRoutedIceFailures;
}

void noteRoutedIce(const QString& host, bool picture)
{
    QMutexLocker locker(&routedIceMutex());
    if (picture) {
        (void) routedIceFailures().remove(host);
        return;
    }
    const int failures = ++routedIceFailures()[host];
    if (failures == kRoutedIceFailures) {
        qCWarning(GstWhepSourceLog).noquote()
            << "WHEP: no picture from" << host << "with ICE on the routed address alone; all addresses from now on";
    }
}

/// The address of this computer that the system routes to @p remote. A UDP "connect" sends nothing; it only
/// picks the route.
QHostAddress routedLocalAddress(const QHostAddress& remote, quint16 port)
{
    QUdpSocket socket;
    socket.connectToHost(remote, port);
    if (!socket.waitForConnected(500)) {
        return QHostAddress();
    }
    return socket.localAddress();
}

/// Runs @p fn on the GUI thread with the session, if it is still open
void withSession(quint64 id, std::function<void(Session&)> fn);
void watchDtls(GstElement* webrtc, quint64 id);

/// One WHEP session: the HTTP side of one webrtcbin. Lives on the GUI thread; reaches the element through a
/// weak reference, so it never keeps it alive. Closing sends DELETE for the server's session.
class Session : public QObject
{
    Q_DECLARE_TR_FUNCTIONS(WhepSource)

public:
    Session(std::shared_ptr<Shared> shared, GWeakRef* element, const QUrl& endpoint, const QByteArray& authorization,
            const QString& stream, bool routedIce, bool trustCertificate)
        : _shared(std::move(shared)),
          _element(element),
          _endpoint(endpoint),
          _authorization(authorization),
          _stream(stream),
          _routedIce(routedIce),
          _trustCertificate(trustCertificate)
    {
        _nam = new QNetworkAccessManager(this);
        // The server is reached through the tunnel; a system proxy has no route there
        _nam->setProxy(QNetworkProxy::NoProxy);

        _offerFallback.setSingleShot(true);
        _offerFallback.setInterval(kOfferFallbackMs);
        (void) connect(&_offerFallback, &QTimer::timeout, this, [this]() { _sendOfferFromElement(true); });

        _loss.setSingleShot(true);
        (void) connect(&_loss, &QTimer::timeout, this, [this]() { _fail(_lossReason); });

        _noMedia.setSingleShot(true);
        _noMedia.setInterval(kNoMediaMs);
        (void) connect(&_noMedia, &QTimer::timeout, this,
                       [this]() { _fail(tr("no video %1 s after connecting").arg(kNoMediaMs / 1000)); });

        _dtls.setSingleShot(true);
        _dtls.setInterval(kDtlsMs);
        (void) connect(&_dtls, &QTimer::timeout, this, [this]() { _fail(tr("no media connection (DTLS)")); });

        _stats.setInterval(kStatsIntervalMs);
        (void) connect(&_stats, &QTimer::timeout, this, &Session::_requestStats);

        _age.start();
    }

    ~Session() override
    {
        g_weak_ref_clear(_element);
        delete _element;
    }

    /// The offer is set on the element; ICE gathering runs
    void localDescriptionSet()
    {
        if (!_shared->offerSent.load()) {
            _offerFallback.start();
        }
    }

    void sendOffer(const QByteArray& sdp, bool complete)
    {
        _offerFallback.stop();
        if (_closing || _postReply || _answered) {
            return;
        }

        QNetworkRequest request = _request(_endpoint);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/sdp"));
        request.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/sdp"));
        if (!_authorization.isEmpty()) {
            request.setRawHeader(QByteArrayLiteral("Authorization"), _authorization);
        }
        request.setTransferTimeout(kPostTimeoutMs);
        _postSentMs = _age.elapsed();
        _postReply = _nam->post(request, sdp);
        _watchCertificate(_postReply);
        (void) connect(_postReply, &QNetworkReply::finished, this, &Session::_postFinished);
        const bool https = (_endpoint.scheme() == QLatin1String("https"));
        qCWarning(GstWhepSourceLog).noquote()
            << "WHEP" << _stream << "offer sent to" << _endpoint.toDisplayString()
            << (!https ? "" : _trustCertificate ? "(certificate not checked)" : "(certificate checked)") << "after"
            << _postSentMs << "ms"
            << (complete ? QString() : QStringLiteral("(ICE gathering unfinished)"));
        qCDebug(GstWhepSourceLog).noquote() << "WHEP offer:" << sdp;
    }

    void remoteDescriptionFailed(const QString& error)
    {
        _fail(tr("the server's answer was not accepted: %1").arg(error));
    }

    /// The answer is set: the DTLS transport exists now and is watched
    void remoteDescriptionSet()
    {
        if (GstElement* const webrtc = _elementRef()) {
            watchDtls(webrtc, _shared->id);
            gst_object_unref(webrtc);
        }
    }

    /// The encrypted media connection (DTLS) is up
    void dtlsConnected()
    {
        if (_dtlsUp || _closing || _failed) {
            return;
        }
        _dtlsUp = true;
        _dtls.stop();
        qCWarning(GstWhepSourceLog).noquote() << "WHEP" << _stream << "DTLS connected after" << _age.elapsed() << "ms";
    }

    /// The server closed the encrypted connection while the stream ran: the session is over
    void dtlsClosed() { _fail(tr("the server ended the session")); }

    void iceConnectionState(int state)
    {
        // Written as warnings so that every attempt reaches the log file, which keeps warnings only unless the
        // category is turned on
        if (state != _iceState) {
            _iceState = state;
            qCWarning(GstWhepSourceLog).noquote()
                << "WHEP" << _stream << "ICE" << iceStateName(state) << "after" << _age.elapsed() << "ms";
        }
        switch (state) {
            case GST_WEBRTC_ICE_CONNECTION_STATE_CONNECTED:
            case GST_WEBRTC_ICE_CONNECTION_STATE_COMPLETED:
                _loss.stop();
                if (_connectedMs < 0) {
                    _connectedMs = _age.elapsed();
                    _requestPair();
                    if (!_dtlsUp) {
                        _dtls.start();
                    }
                    if (!_gotFrame) {
                        _noMedia.start();
                    }
                }
                break;
            case GST_WEBRTC_ICE_CONNECTION_STATE_DISCONNECTED:
                if ((_connectedMs >= 0) && !_loss.isActive()) {
                    _loseAfter(tr("connection lost"), kDisconnectedGraceMs);
                }
                break;
            case GST_WEBRTC_ICE_CONNECTION_STATE_FAILED:
                if (_connectedMs >= 0) {
                    _loseAfter(tr("connection lost"), 0);
                } else {
                    // The answer named only addresses or a UDP port this computer cannot reach
                    _fail(tr("no media connection (ICE failed): the server's UDP port is not reachable"));
                }
                break;
            default:
                break;
        }
    }

    void connectionFailed()
    {
        if (_connectedMs >= 0) {
            _loseAfter(tr("connection lost"), 0);
        } else {
            _fail(tr("no media connection (DTLS)"));
        }
    }

    void selectedPair(const QString& pair)
    {
        if (pair.isEmpty() && !_pairRetried) {
            _pairRetried = true;
            QTimer::singleShot(kPairRetryMs, this, &Session::_requestPair);
            return;
        }
        qCWarning(GstWhepSourceLog).noquote()
            << "WHEP" << _stream << "ICE pair" << (pair.isEmpty() ? QStringLiteral("unknown") : pair);
    }

    void firstFrame()
    {
        _gotFrame = true;
        _dtlsUp = true;
        _dtls.stop();
        _noMedia.stop();
        qCWarning(GstWhepSourceLog).noquote()
            << "WHEP" << _stream << "first video frame after" << _age.elapsed() << "ms";
        WebRtcVideoStatus::instance()->reportWorking(_stream);
    }

    void statsReceived(const StatsSample& sample)
    {
        const quint64 frames = _shared->videoFrames.load();
        const double seconds = static_cast<double>(_age.elapsed() - _lastStatsMs) / 1000.0;
        _lastStatsMs = _age.elapsed();
        if (!sample.valid || (seconds <= 0)) {
            return;
        }
        const auto delta = [](quint64 now, quint64 before) { return now - qMin(now, before); };
        const auto real = [](quint64 value) { return static_cast<double>(value); };
        const quint64 packets = delta(sample.packetsReceived, _last.packetsReceived);
        const quint64 lost = delta(sample.lost, _last.lost);
        const double lossPercent = (packets + lost) > 0 ? (100.0 * real(lost) / real(packets + lost)) : 0.0;
        const double kbps = real(delta(sample.bytesReceived, _last.bytesReceived)) * 8.0 / 1000.0 / seconds;
        const double fps = real(delta(frames, _lastFrames)) / seconds;
        const auto ms = [](double value) {
            return (value >= 0) ? QStringLiteral("%1 ms").arg(qRound(value)) : QStringLiteral("n/a");
        };
        // A warning, so that it reaches the log file while WHEP is being brought up
        qCWarning(GstWhepSourceLog).noquote()
            << QStringLiteral(
                   "WHEP %1: %2 fps, %3 kbit/s, lost %4 (%5%), late %6, nack %7, pli %8, rtt %9, jitter %10, %11")
                   .arg(_stream)
                   .arg(fps, 0, 'f', 1)
                   .arg(qRound(kbps))
                   .arg(lost)
                   .arg(lossPercent, 0, 'f', 1)
                   .arg(delta(sample.late, _last.late))
                   .arg(delta(sample.nacks, _last.nacks))
                   .arg(delta(sample.pli, _last.pli))
                   .arg(ms(_rttMs), ms(sample.jitterMs), sample.path);
        _last = sample;
        _lastFrames = frames;
    }

    /// The element is gone: DELETE the server's session (after the offer's answer, if it is still on its way)
    void close()
    {
        // Answered and connected (or not) without a picture: counts against ICE on the routed address
        if (_routedIce && (_answered || _gotFrame)) {
            noteRoutedIce(_endpoint.host(), _gotFrame);
        }
        _closing = true;
        _offerFallback.stop();
        _loss.stop();
        _noMedia.stop();
        _dtls.stop();
        _stats.stop();
        if (_postReply) {
            return;  // _postFinished goes on from here
        }
        _deleteResource();
    }

private:
    GstElement* _elementRef() const { return static_cast<GstElement*>(g_weak_ref_get(_element)); }

    static QNetworkRequest _request(const QUrl& url)
    {
        QNetworkRequest request(url);
        // The same HTTP/1.1 with and without TLS; https would switch to HTTP/2 otherwise
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        return request;
    }

    /// The certificate of an https server that does not pass the check: accepted for a camera set to trust it,
    /// refused for the others. For this request only, not for the program.
    void _watchCertificate([[maybe_unused]] QNetworkReply* reply)
    {
#if QT_CONFIG(ssl)
        (void) connect(reply, &QNetworkReply::sslErrors, this, [this, reply](const QList<QSslError>& errors) {
            const QString reason = certificateReason(errors);
            if (_trustCertificate) {
                reply->ignoreSslErrors();
            } else {
                _certificateError = reason;
            }
            if (!_certificateLogged) {
                _certificateLogged = true;
                const QSslCertificate certificate = errors.isEmpty() ? QSslCertificate() : errors.constFirst().certificate();
                QStringList kinds;
                for (const QSslError& error : errors) {
                    kinds.append(error.errorString());
                }
                qCWarning(GstWhepSourceLog).noquote()
                    << "WHEP" << _stream << "server certificate" << (_trustCertificate ? "accepted although:" : "refused:")
                    << kinds.join(QStringLiteral("; ")) << "- subject"
                    << certificate.subjectInfo(QSslCertificate::CommonName).join(QLatin1Char(' ')) << "SHA-256"
                    << certificate.digest(QCryptographicHash::Sha256).toHex(':');
            }
        });
#endif
    }

    void _sendOfferFromElement(bool fallback)
    {
        if (_shared->offerSent.exchange(true)) {
            return;
        }
        GstElement* const webrtc = _elementRef();
        if (!webrtc) {
            return;
        }
        GstWebRTCSessionDescription* description = nullptr;
        g_object_get(webrtc, "local-description", &description, nullptr);
        gst_object_unref(webrtc);
        if (!description) {
            _fail(tr("no offer"));
            return;
        }
        gchar* const text = gst_sdp_message_as_text(description->sdp);
        gst_webrtc_session_description_free(description);
        sendOffer(QByteArray(text), !fallback);
        g_free(text);
    }

    void _postFinished()
    {
        QNetworkReply* const reply = _postReply;
        _postReply = nullptr;
        reply->deleteLater();

        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // An answer that did not come in time was aborted: nothing to read then
        const QByteArray body = reply->isOpen() ? reply->readAll() : QByteArray();
        const QByteArray location = reply->rawHeader(QByteArrayLiteral("Location"));
        if (!location.isEmpty()) {
            _resource = _endpoint.resolved(QUrl::fromEncoded(location));
        }

        if (_closing) {
            _deleteResource();
            return;
        }
        if (status == 0) {
            qCWarning(GstWhepSourceLog).noquote()
                << "WHEP" << _stream << "no HTTP answer after" << (_age.elapsed() - _postSentMs) << "ms:" << reply->error()
                << reply->errorString();
            if (!_certificateError.isEmpty()) {
                _fail(tr("the server's certificate is not trusted: %1. If the server is yours, turn on \"Trust a "
                         "self-signed certificate\" for this camera")
                          .arg(_certificateError),
                      true);
            } else if (reply->error() == QNetworkReply::SslHandshakeFailedError) {
                _fail(tr("the secure connection (TLS) failed: %1").arg(reply->errorString()));
            } else {
                _fail(tr("WHEP server: %1").arg(networkReason(reply->error())));
            }
            return;
        }
        if ((status != 201) && (status != 200)) {
            const QString message = serverMessage(body);
            qCWarning(GstWhepSourceLog).noquote() << "WHEP" << _stream << "answer" << status << "after"
                                                  << (_age.elapsed() - _postSentMs) << "ms:" << message;
            if ((status == 400) && message.contains(QLatin1String("HTTP request to an HTTPS server"))) {
                _fail(tr("the server takes https only: change http:// to https:// in the address of the stream"), true);
                return;
            }
            QString reason;
            switch (status) {
                case 404:
                    // MediaMTX: a path that is set up but has no publisher now, i.e. the vehicle does not send it
                    if (message.startsWith(QLatin1String("no stream is available"))) {
                        _fail(tr("the vehicle is not sending this stream to the server now (WHEP 404)"));
                        return;
                    }
                    reason = tr("the server has no such stream (WHEP 404)");
                    break;
                case 401:
                case 403:
                    reason = tr("access denied (%1)").arg(status);
                    break;
                case 405:
                    reason = tr("not a WHEP address (405)");
                    break;
                default:
                    reason = tr("the server refused (%1)").arg(status);
                    break;
            }
            _fail(message.isEmpty() ? reason : QStringLiteral("%1: %2").arg(reason, message));
            return;
        }

        qCDebug(GstWhepSourceLog).noquote() << "WHEP answer:" << body;
        _answered = true;

        const QString host = _endpoint.host();
        const AnswerCandidates candidates = keepCandidatesOn(body, host);
        const QString kept =
            (candidates.onHost > 0)
                ? QStringLiteral("ICE candidates: %1 of %2 kept, on %3")
                      .arg(candidates.onHost)
                      .arg(candidates.total)
                      .arg(host)
                : QStringLiteral("ICE candidates: none of %1 on %2, all kept").arg(candidates.total).arg(host);
        qCWarning(GstWhepSourceLog).noquote()
            << "WHEP" << _stream << "answer" << status << "after" << (_age.elapsed() - _postSentMs) << "ms, session"
            << (_resource.isValid() ? _resource.path() : QStringLiteral("without address")) << "-" << kept;

        GstSDPMessage* sdp = nullptr;
        if ((gst_sdp_message_new_from_text(candidates.sdp.constData(), &sdp) != GST_SDP_OK) || !sdp) {
            if (sdp) {
                gst_sdp_message_free(sdp);
            }
            _fail(tr("the server's answer is not SDP"));
            return;
        }
        GstWebRTCSessionDescription* const answer = gst_webrtc_session_description_new(GST_WEBRTC_SDP_TYPE_ANSWER, sdp);
        GstElement* const webrtc = _elementRef();
        if (!webrtc) {
            gst_webrtc_session_description_free(answer);
            return;
        }
        GstPromise* const promise =
            gst_promise_new_with_change_func(&Session::_onRemoteDescriptionSet, new quint64(_shared->id),
                                             [](gpointer id) { delete static_cast<quint64*>(id); });
        g_signal_emit_by_name(webrtc, "set-remote-description", answer, promise);
        gst_webrtc_session_description_free(answer);
        gst_object_unref(webrtc);
        _stats.start();
    }

    static void _onRemoteDescriptionSet(GstPromise* promise, gpointer data)
    {
        const quint64 id = *static_cast<quint64*>(data);
        QString error;
        if (gst_promise_wait(promise) != GST_PROMISE_RESULT_REPLIED) {
            error = QStringLiteral("no reply");
        } else if (const GstStructure* const reply = gst_promise_get_reply(promise)) {
            GError* gerror = nullptr;
            if (gst_structure_get(reply, "error", G_TYPE_ERROR, &gerror, nullptr) && gerror) {
                error = QString::fromUtf8(gerror->message);
                g_error_free(gerror);
            }
        }
        gst_promise_unref(promise);
        if (!error.isEmpty()) {
            withSession(id, [error](Session& session) { session.remoteDescriptionFailed(error); });
        } else {
            withSession(id, [](Session& session) { session.remoteDescriptionSet(); });
        }
    }

    /// Ends the session after @p minDelayMs, or once kSettleMs have passed since the connection was made, whichever
    /// is later, unless ICE connects again before
    void _loseAfter(const QString& reason, int minDelayMs)
    {
        const qint64 settleLeft = kSettleMs - (_age.elapsed() - _connectedMs);
        const int delayMs = static_cast<int>(qMax<qint64>(minDelayMs, settleLeft));
        if (delayMs <= 0) {
            _fail(reason);
            return;
        }
        if (_loss.isActive() && (_loss.remainingTime() <= delayMs)) {
            return;
        }
        _lossReason = reason;
        _loss.start(delayMs);
    }

    void _requestPair()
    {
        GstElement* const webrtc = _elementRef();
        if (!webrtc) {
            return;
        }
        GstPromise* const promise = gst_promise_new_with_change_func(
            &Session::_onPairStats, new quint64(_shared->id), [](gpointer id) { delete static_cast<quint64*>(id); });
        g_signal_emit_by_name(webrtc, "get-stats", nullptr, promise);
        gst_object_unref(webrtc);
    }

    static void _onPairStats(GstPromise* promise, gpointer data)
    {
        const quint64 id = *static_cast<quint64*>(data);
        QString pair;
        if (gst_promise_wait(promise) == GST_PROMISE_RESULT_REPLIED) {
            if (const GstStructure* const reply = gst_promise_get_reply(promise)) {
                pair = _parseStats(reply).pair;
            }
        }
        gst_promise_unref(promise);
        withSession(id, [pair](Session& session) { session.selectedPair(pair); });
    }

    void _requestStats()
    {
        _measureRtt();
        GstElement* const webrtc = _elementRef();
        if (!webrtc) {
            return;
        }
        GstPromise* const promise = gst_promise_new_with_change_func(
            &Session::_onStats, new quint64(_shared->id), [](gpointer id) { delete static_cast<quint64*>(id); });
        g_signal_emit_by_name(webrtc, "get-stats", nullptr, promise);
        gst_object_unref(webrtc);
    }

    /// RTCP gives a receiver no round trip, and MediaMTX does not use RTX, so it is timed on the signalling
    /// connection instead: an OPTIONS request (answered at once, without a session) on the same path as the media
    void _measureRtt()
    {
        if (_rttReply) {
            return;
        }
        QNetworkRequest request = _request(_endpoint);
        request.setTransferTimeout(kStatsIntervalMs);
        _rttTimer.start();
        _rttReply = _nam->sendCustomRequest(request, QByteArrayLiteral("OPTIONS"));
        _watchCertificate(_rttReply);
        (void) connect(_rttReply, &QNetworkReply::finished, this, [this]() {
            const bool ok = (_rttReply->error() == QNetworkReply::NoError);
            _rttMs = ok ? static_cast<double>(_rttTimer.elapsed()) : -1;
            _rttReply->deleteLater();
            _rttReply = nullptr;
        });
    }

    static void _onStats(GstPromise* promise, gpointer data)
    {
        const quint64 id = *static_cast<quint64*>(data);
        StatsSample sample;
        if (gst_promise_wait(promise) == GST_PROMISE_RESULT_REPLIED) {
            if (const GstStructure* const reply = gst_promise_get_reply(promise)) {
                sample = _parseStats(reply);
            }
        }
        gst_promise_unref(promise);
        withSession(id, [sample](Session& session) { session.statsReceived(sample); });
    }

    static StatsSample _parseStats(const GstStructure* reply)
    {
        StatsSample sample;
        QHash<QString, QString> candidates;  // candidate id → "udp 10.0.0.1:8189"
        QHash<QString, QString> types;       // candidate id → "host", "srflx", ...
        QString selectedLocal;
        QString selectedRemote;
        const int fields = gst_structure_n_fields(reply);
        for (int i = 0; i < fields; i++) {
            const GValue* const value = gst_structure_get_value(reply, gst_structure_nth_field_name(reply, i));
            if (!value || !GST_VALUE_HOLDS_STRUCTURE(value)) {
                continue;
            }
            const GstStructure* const stat = gst_value_get_structure(value);
            GstWebRTCStatsType type;
            if (!gst_structure_get(stat, "type", GST_TYPE_WEBRTC_STATS_TYPE, &type, nullptr)) {
                continue;
            }
            if ((type == GST_WEBRTC_STATS_INBOUND_RTP) &&
                (g_strcmp0(gst_structure_get_string(stat, "kind"), "video") == 0)) {
                guint64 u64 = 0;
                guint u32 = 0;
                gdouble dbl = 0;
                sample.valid = true;
                if (gst_structure_get_uint64(stat, "bytes-received", &u64)) {
                    sample.bytesReceived = u64;
                }
                if (gst_structure_get_uint64(stat, "packets-received", &u64)) {
                    sample.packetsReceived = u64;
                }
                if (gst_structure_get_uint(stat, "pli-count", &u32)) {
                    sample.pli = u32;
                }
                if (gst_structure_get_double(stat, "jitter", &dbl)) {
                    sample.jitterMs = dbl * 1000.0;
                }
                GstStructure* jitterBuffer = nullptr;
                if (gst_structure_get(stat, "gst-rtpjitterbuffer-stats", GST_TYPE_STRUCTURE, &jitterBuffer, nullptr) &&
                    jitterBuffer) {
                    guint64 number = 0;
                    if (gst_structure_get_uint64(jitterBuffer, "num-lost", &number)) {
                        sample.lost = number;
                    }
                    if (gst_structure_get_uint64(jitterBuffer, "num-late", &number)) {
                        sample.late = number;
                    }
                    if (gst_structure_get_uint64(jitterBuffer, "rtx-count", &number)) {
                        sample.nacks = number;
                    }
                    gst_structure_free(jitterBuffer);
                }
            } else if ((type == GST_WEBRTC_STATS_REMOTE_CANDIDATE) || (type == GST_WEBRTC_STATS_LOCAL_CANDIDATE)) {
                guint port = 0;
                (void) gst_structure_get_uint(stat, "port", &port);
                const QString id = QString::fromUtf8(gst_structure_get_string(stat, "id"));
                candidates.insert(id, QStringLiteral("%1 %2:%3")
                                          .arg(QString::fromUtf8(gst_structure_get_string(stat, "protocol")),
                                               QString::fromUtf8(gst_structure_get_string(stat, "address")))
                                          .arg(port));
                // A string in the GStreamer versions in use; anything else is left out
                if (const gchar* const candidateType = gst_structure_get_string(stat, "candidate-type")) {
                    types.insert(id, QString::fromUtf8(candidateType));
                }
            } else if (type == GST_WEBRTC_STATS_CANDIDATE_PAIR) {
                // webrtcbin reports the selected pair only
                selectedLocal = QString::fromUtf8(gst_structure_get_string(stat, "local-candidate-id"));
                selectedRemote = QString::fromUtf8(gst_structure_get_string(stat, "remote-candidate-id"));
            }
        }
        sample.path = candidates.value(selectedRemote, QStringLiteral("path unknown"));
        if (candidates.contains(selectedLocal) && candidates.contains(selectedRemote)) {
            const auto describe = [&candidates, &types](const QString& id) {
                const QString type = types.value(id);
                return type.isEmpty() ? candidates.value(id)
                                      : QStringLiteral("%1 (%2)").arg(candidates.value(id), type);
            };
            sample.pair =
                QStringLiteral("local %1 <-> remote %2").arg(describe(selectedLocal), describe(selectedRemote));
        }
        return sample;
    }

    /// @p lasting: a problem of the settings, no use waiting for the stream to come back
    void _fail(const QString& reason, bool lasting = false)
    {
        if (_failed || _closing) {
            return;
        }
        _failed = true;
        _offerFallback.stop();
        _loss.stop();
        _noMedia.stop();
        _dtls.stop();
        qCWarning(GstWhepSourceLog).noquote() << "WHEP" << _stream << "failed:" << reason;
        WebRtcVideoStatus::instance()->reportProblem(_stream, reason, lasting);
        if (GstElement* const webrtc = _elementRef()) {
            postElementError(webrtc, QStringLiteral("WHEP %1: %2").arg(_stream, reason));
            gst_object_unref(webrtc);
        }
    }

    void _deleteResource()
    {
        if (!_resource.isValid()) {
            deleteLater();
            return;
        }
        QNetworkRequest request = _request(_resource);
        if (!_authorization.isEmpty()) {
            request.setRawHeader(QByteArrayLiteral("Authorization"), _authorization);
        }
        request.setTransferTimeout(kDeleteTimeoutMs);
        QNetworkReply* const reply = _nam->deleteResource(request);
        _watchCertificate(reply);
        const QString path = _resource.path();
        (void) connect(reply, &QNetworkReply::finished, this, [this, reply, path]() {
            qCInfo(GstWhepSourceLog).noquote()
                << "WHEP" << _stream << "session" << path
                << "closed:" << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()
                << ((reply->error() == QNetworkReply::NoError) ? QString() : networkReason(reply->error()));
            reply->deleteLater();
            deleteLater();
        });
        _resource.clear();
    }

    std::shared_ptr<Shared> _shared;
    GWeakRef* _element;
    const QUrl _endpoint;
    const QByteArray _authorization;
    const QString _stream;
    const bool _routedIce;         ///< ICE gathers on the address routed to the server only
    const bool _trustCertificate;  ///< The server's certificate is accepted whatever is wrong with it
    QString _certificateError;     ///< Why it was refused, empty when it was not
    bool _certificateLogged = false;

    QNetworkAccessManager* _nam = nullptr;
    QNetworkReply* _postReply = nullptr;
    QNetworkReply* _rttReply = nullptr;
    QElapsedTimer _rttTimer;
    double _rttMs = -1;
    QUrl _resource;
    QTimer _offerFallback;
    QTimer _loss;
    QString _lossReason;
    QTimer _noMedia;
    QTimer _dtls;
    QTimer _stats;
    QElapsedTimer _age;
    qint64 _postSentMs = 0;
    qint64 _connectedMs = -1;  ///< When ICE first connected, by _age; -1 before
    int _iceState = -1;
    bool _pairRetried = false;
    bool _answered = false;
    bool _dtlsUp = false;
    bool _gotFrame = false;
    bool _failed = false;
    bool _closing = false;

    StatsSample _last;
    quint64 _lastFrames = 0;
    qint64 _lastStatsMs = 0;
};

void withSession(quint64 id, std::function<void(Session&)> fn)
{
    postToGui([id, fn = std::move(fn)]() {
        if (Session* const session = sessions().value(id)) {
            fn(*session);
        }
    });
}

// ---- element side: GStreamer threads ----

void sendOfferFromElement(GstElement* webrtc, Shared& shared)
{
    if (shared.offerSent.exchange(true)) {
        return;
    }
    GstWebRTCSessionDescription* description = nullptr;
    g_object_get(webrtc, "local-description", &description, nullptr);
    if (!description) {
        postElementError(webrtc, QStringLiteral("WHEP: no local description"));
        return;
    }
    gchar* const text = gst_sdp_message_as_text(description->sdp);
    gst_webrtc_session_description_free(description);
    const QByteArray sdp(text);
    g_free(text);
    withSession(shared.id, [sdp](Session& session) { session.sendOffer(sdp, true); });
}

void onOfferCreated(GstPromise* promise, gpointer data)
{
    GstElement* const webrtc = static_cast<GstElement*>(data);
    GstWebRTCSessionDescription* offer = nullptr;
    QString error;
    if (gst_promise_wait(promise) != GST_PROMISE_RESULT_REPLIED) {
        error = QStringLiteral("no reply");
    } else if (const GstStructure* const reply = gst_promise_get_reply(promise)) {
        GError* gerror = nullptr;
        if (gst_structure_get(reply, "error", G_TYPE_ERROR, &gerror, nullptr) && gerror) {
            error = QString::fromUtf8(gerror->message);
            g_error_free(gerror);
        } else {
            (void) gst_structure_get(reply, "offer", GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &offer, nullptr);
        }
    }
    gst_promise_unref(promise);

    auto* const ctx = static_cast<ElementContext*>(g_object_get_data(G_OBJECT(webrtc), kContextKey));
    if (!offer || !ctx) {
        postElementError(webrtc, QStringLiteral("WHEP: offer not created %1").arg(error));
        return;
    }
    g_signal_emit_by_name(webrtc, "set-local-description", offer, nullptr);
    gst_webrtc_session_description_free(offer);

    withSession(ctx->shared->id, [](Session& session) { session.localDescriptionSet(); });
    // Gathering may have completed already: nothing else would send the offer then
    GstWebRTCICEGatheringState gathering = GST_WEBRTC_ICE_GATHERING_STATE_NEW;
    g_object_get(webrtc, "ice-gathering-state", &gathering, nullptr);
    if (gathering == GST_WEBRTC_ICE_GATHERING_STATE_COMPLETE) {
        sendOfferFromElement(webrtc, *ctx->shared);
    }
}

void onNegotiationNeeded(GstElement* webrtc, gpointer data)
{
    auto* const ctx = static_cast<ElementContext*>(data);
    if (ctx->shared->offerRequested.exchange(true)) {
        return;
    }
    GstPromise* const promise = gst_promise_new_with_change_func(onOfferCreated, webrtc, nullptr);
    g_signal_emit_by_name(webrtc, "create-offer", nullptr, promise);
}

void onGatheringState(GstElement* webrtc, GParamSpec*, gpointer data)
{
    auto* const ctx = static_cast<ElementContext*>(data);
    GstWebRTCICEGatheringState state = GST_WEBRTC_ICE_GATHERING_STATE_NEW;
    g_object_get(webrtc, "ice-gathering-state", &state, nullptr);
    if (state != GST_WEBRTC_ICE_GATHERING_STATE_COMPLETE) {
        return;
    }
    // The local description holds all candidates now: the offer goes whole, no trickle ICE
    GstWebRTCSessionDescription* description = nullptr;
    g_object_get(webrtc, "local-description", &description, nullptr);
    if (!description) {
        return;  // gathering finished before the offer was set; onOfferCreated sends it
    }
    gst_webrtc_session_description_free(description);
    sendOfferFromElement(webrtc, *ctx->shared);
}

void onIceConnectionState(GstElement* webrtc, GParamSpec*, gpointer data)
{
    auto* const ctx = static_cast<ElementContext*>(data);
    GstWebRTCICEConnectionState state = GST_WEBRTC_ICE_CONNECTION_STATE_NEW;
    g_object_get(webrtc, "ice-connection-state", &state, nullptr);
    withSession(ctx->shared->id, [state](Session& session) { session.iceConnectionState(state); });
}

void onConnectionState(GstElement* webrtc, GParamSpec*, gpointer data)
{
    auto* const ctx = static_cast<ElementContext*>(data);
    GstWebRTCPeerConnectionState state = GST_WEBRTC_PEER_CONNECTION_STATE_NEW;
    g_object_get(webrtc, "connection-state", &state, nullptr);
    if (state == GST_WEBRTC_PEER_CONNECTION_STATE_FAILED) {
        withSession(ctx->shared->id, [](Session& session) { session.connectionFailed(); });
    } else if ((state == GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED) &&
               (GST_STATE_TARGET(webrtc) == GST_STATE_PLAYING)) {
        // ICE and DTLS up; the DTLS transport says so too where it is watched. On the way down the closed transports
        // count as connected as well.
        withSession(ctx->shared->id, [](Session& session) { session.dtlsConnected(); });
    }
}

/// User data of a DTLS transport's state handler
struct DtlsWatch
{
    quint64 id;
    GWeakRef element;  ///< the webrtcbin, to tell its own shutdown from the server closing
};

void onDtlsState(GObject* transport, GParamSpec*, gpointer data)
{
    auto* const watch = static_cast<DtlsWatch*>(data);
    GstWebRTCDTLSTransportState state = GST_WEBRTC_DTLS_TRANSPORT_STATE_NEW;
    g_object_get(transport, "state", &state, nullptr);
    if (state == GST_WEBRTC_DTLS_TRANSPORT_STATE_CONNECTED) {
        withSession(watch->id, [](Session& session) { session.dtlsConnected(); });
    } else if (state == GST_WEBRTC_DTLS_TRANSPORT_STATE_CLOSED) {
        // Closed while the element still plays: the server ended the session (close_notify). webrtcbin counts a
        // closed transport as connected, so its connection state does not show this.
        GstElement* const webrtc = static_cast<GstElement*>(g_weak_ref_get(&watch->element));
        const bool playing = webrtc && (GST_STATE_TARGET(webrtc) == GST_STATE_PLAYING);
        if (webrtc) {
            gst_object_unref(webrtc);
        }
        if (playing) {
            withSession(watch->id, [](Session& session) { session.dtlsClosed(); });
        }
    }
}

void watchDtls(GstElement* webrtc, quint64 id)
{
    GArray* transceivers = nullptr;
    g_signal_emit_by_name(webrtc, "get-transceivers", &transceivers);
    if (!transceivers) {
        return;
    }
    QList<gpointer> watched;  // the transceivers share one transport (BUNDLE)
    for (guint i = 0; i < transceivers->len; i++) {
        GstWebRTCRTPReceiver* receiver = nullptr;
        g_object_get(g_array_index(transceivers, GstWebRTCRTPTransceiver*, i), "receiver", &receiver, nullptr);
        if (!receiver) {
            continue;
        }
        GstWebRTCDTLSTransport* transport = nullptr;
        g_object_get(receiver, "transport", &transport, nullptr);
        gst_object_unref(receiver);
        if (!transport) {
            continue;
        }
        if (!watched.contains(transport)) {
            watched.append(transport);
            auto* const watch = new DtlsWatch{id, {}};
            g_weak_ref_init(&watch->element, webrtc);
            (void) g_signal_connect_data(
                transport, "notify::state", G_CALLBACK(onDtlsState), watch,
                [](gpointer data, GClosure*) {
                    auto* const done = static_cast<DtlsWatch*>(data);
                    g_weak_ref_clear(&done->element);
                    delete done;
                },
                static_cast<GConnectFlags>(0));
            // A state reached before the handler was connected
            onDtlsState(G_OBJECT(transport), nullptr, watch);
        }
        gst_object_unref(transport);
    }
    g_array_unref(transceivers);
}

bool rtpMarker(GstBuffer* buffer)
{
    guint8 second = 0;
    return (gst_buffer_extract(buffer, 1, &second, 1) == 1) && (second & 0x80);
}

GstPadProbeReturn countVideoFrames(GstPad*, GstPadProbeInfo* info, gpointer data)
{
    Shared& shared = **static_cast<std::shared_ptr<Shared>*>(data);
    quint64 frames = 0;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        frames = rtpMarker(GST_PAD_PROBE_INFO_BUFFER(info)) ? 1 : 0;
    } else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList* const list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
        for (guint i = 0; i < gst_buffer_list_length(list); i++) {
            frames += rtpMarker(gst_buffer_list_get(list, i)) ? 1 : 0;
        }
    }
    if ((frames > 0) && (shared.videoFrames.fetch_add(frames) == 0)) {
        withSession(shared.id, [](Session& session) { session.firstFrame(); });
    }
    return GST_PAD_PROBE_OK;
}

/// Runs after the source factory linked the pad (each pad to its branch or a fakesink): counts the video frames
void onPadAdded(GstElement*, GstPad* pad, gpointer data)
{
    auto* const ctx = static_cast<ElementContext*>(data);
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC) {
        return;
    }

    bool video = false;
    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (!caps) {
        caps = gst_pad_query_caps(pad, nullptr);
    }
    if (caps) {
        if (gst_caps_get_size(caps) > 0) {
            const gchar* const media = gst_structure_get_string(gst_caps_get_structure(caps, 0), "media");
            video = (g_strcmp0(media, "video") == 0);
        }
        gchar* const text = gst_caps_to_string(caps);
        qCInfo(GstWhepSourceLog) << "WHEP stream pad" << GST_PAD_NAME(pad) << (text ? text : "");
        g_free(text);
        gst_caps_unref(caps);
    }

    if (video) {
        (void) gst_pad_add_probe(
            pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
            countVideoFrames, new std::shared_ptr<Shared>(ctx->shared),
            [](gpointer p) { delete static_cast<std::shared_ptr<Shared>*>(p); });
    }
}

void destroyContext(gpointer data)
{
    auto* const ctx = static_cast<ElementContext*>(data);
    const quint64 id = ctx->shared->id;
    delete ctx;
    postToGui([id]() {
        if (Session* const session = sessions().take(id)) {
            session->close();
        }
    });
}

bool addTransceiver(GstElement* webrtc, const char* capsText)
{
    GstCaps* const caps = gst_caps_from_string(capsText);
    if (!caps) {
        return false;
    }
    GstWebRTCRTPTransceiver* transceiver = nullptr;
    g_signal_emit_by_name(webrtc, "add-transceiver", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_RECVONLY, caps, &transceiver);
    gst_caps_unref(caps);
    if (!transceiver) {
        return false;
    }
    // NACK: lost packets are asked again within the jitter buffer's time, as browsers do
    g_object_set(transceiver, "do-nack", TRUE, nullptr);
    gst_object_unref(transceiver);
    return true;
}

/// The jitter buffer asks for a packet again once a later one shows the gap, not when the next one is merely
/// due: on a jittery link (Starlink) the timer would ask for many packets that are only a little late.
void onNewJitterBuffer(GstElement*, GstElement* jitterBuffer, guint, guint, gpointer)
{
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(jitterBuffer), "rtx-next-seqnum")) {
        g_object_set(jitterBuffer, "rtx-next-seqnum", FALSE, nullptr);
    }
}

void setIfExists(GObject* object, const char* property, const GValue* value)
{
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(object), property)) {
        g_object_set_property(object, property, value);
    }
}

}  // namespace

bool isWhepUrl(const QString& uri)
{
    const QString scheme = QUrl(uri.trimmed()).scheme().toLower();
    return (scheme == QLatin1String("http")) || (scheme == QLatin1String("https")) ||
           (scheme == QLatin1String("whep")) || (scheme == QLatin1String("wheps"));
}

QUrl endpointUrl(const QString& uri)
{
    QUrl url(uri.trimmed());
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("whep")) {
        url.setScheme(QStringLiteral("http"));
    } else if (scheme == QLatin1String("wheps")) {
        url.setScheme(QStringLiteral("https"));
    }
    url.setUserInfo(QString());
    // The MediaMTX page of a stream (http://server:8889/path) takes its WHEP endpoint below it
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    if (!path.endsWith(QLatin1String("/whep"), Qt::CaseInsensitive)) {
        path += QStringLiteral("/whep");
    }
    url.setPath(path);
    return url;
}

QString streamName(const QString& uri)
{
    QString path = endpointUrl(uri).path();
    path.chop(5);  // "/whep"
    while (path.startsWith(QLatin1Char('/'))) {
        path.remove(0, 1);
    }
    return path.isEmpty() ? endpointUrl(uri).host() : path;
}

AnswerCandidates keepCandidatesOn(const QByteArray& sdp, const QString& host)
{
    AnswerCandidates result;
    result.sdp = sdp;
    const QHostAddress hostAddress(host);
    const QList<QByteArray> lines = sdp.split('\n');
    QList<QByteArray> kept;
    kept.reserve(lines.size());
    for (const QByteArray& line : lines) {
        if (!line.startsWith("a=candidate:")) {
            kept.append(line);
            continue;
        }
        result.total++;
        // a=candidate:<foundation> <component> <transport> <priority> <address> <port> typ <type> ...
        const QList<QByteArray> fields = line.mid(12).simplified().split(' ');
        if (!hostAddress.isNull() && (fields.size() > 4) &&
            QHostAddress(QString::fromLatin1(fields.at(4))).isEqual(hostAddress)) {
            result.onHost++;
            kept.append(line);
        }
    }
    if (result.onHost > 0) {
        result.sdp = kept.join('\n');
    }
    return result;
}

GstElement* createSource(const QString& uri, bool audio, unsigned latencyMs, bool dropLate)
{
    const QUrl url(uri.trimmed());
    const QUrl endpoint = endpointUrl(uri);
    if (endpoint.host().isEmpty()) {
        qCCritical(GstWhepSourceLog) << "Invalid WHEP address" << endpoint.toDisplayString();
        return nullptr;
    }

    GstElement* const webrtc = gst_element_factory_make("webrtcbin", "source");
    if (!webrtc) {
        qCCritical(GstWhepSourceLog) << "webrtcbin is missing (GStreamer plugins webrtc, nice, dtls, srtp)";
        return nullptr;
    }

    g_object_set(webrtc, "bundle-policy", GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE, "latency", latencyMs, nullptr);
    // Media over UDP only: over TCP every lost packet would hold up the ones after it, as with RTSP over TCP
    const QString stream = streamName(uri);
    GObject* ice = nullptr;
    g_object_get(webrtc, "ice-agent", &ice, nullptr);
    bool routedIce = false;
    if (ice) {
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(ice), "ice-tcp")) {
            g_object_set(ice, "ice-tcp", FALSE, nullptr);
        }
        // Gathering on the address the system routes to the server only. On every address of this computer
        // (LAN, Wi-Fi, Starlink, virtual adapters) libnice checks pairs that cannot work, and the connection then
        // took up to 20 s on some attempts. A host where that brought no picture twice gets all addresses.
        const QHostAddress host(endpoint.host());
        if (!host.isNull() && (host.protocol() == QAbstractSocket::IPv4Protocol) && useRoutedIce(endpoint.host()) &&
            g_signal_lookup("add-local-ip-address", G_OBJECT_TYPE(ice))) {
            const QHostAddress local = routedLocalAddress(
                host, static_cast<quint16>(endpoint.port(endpoint.scheme() == QStringLiteral("https") ? 443 : 80)));
            if (!local.isNull() && (local.protocol() == QAbstractSocket::IPv4Protocol)) {
                gboolean added = FALSE;
                g_signal_emit_by_name(ice, "add-local-ip-address", local.toString().toUtf8().constData(), &added);
                routedIce = (added != FALSE);
                qCWarning(GstWhepSourceLog).noquote()
                    << "WHEP" << stream << "ICE on" << local.toString()
                    << (routedIce ? "only, the route to the server" : "could not be set; all addresses");
            }
        }
        g_object_unref(ice);
    }

    // The jitter buffers inside webrtcbin: late packets are dropped on request, and the video is not delayed to
    // match the audio (an offset beyond 1 ms between the two is ignored)
    if (GstElement* const rtpbin = gst_bin_get_by_name(GST_BIN(webrtc), "rtpbin")) {
        GValue value = G_VALUE_INIT;
        g_value_init(&value, G_TYPE_BOOLEAN);
        g_value_set_boolean(&value, dropLate ? TRUE : FALSE);
        setIfExists(G_OBJECT(rtpbin), "drop-on-latency", &value);
        g_value_unset(&value);
        g_value_init(&value, G_TYPE_INT64);
        g_value_set_int64(&value, 1000000);
        setIfExists(G_OBJECT(rtpbin), "max-ts-offset", &value);
        g_value_unset(&value);
        (void) g_signal_connect(rtpbin, "new-jitterbuffer", G_CALLBACK(onNewJitterBuffer), nullptr);
        gst_object_unref(rtpbin);
    } else {
        qCDebug(GstWhepSourceLog) << "webrtcbin has no rtpbin named rtpbin; jitter buffer left at its defaults";
    }

    if (!addTransceiver(webrtc, kVideoCaps)) {
        qCCritical(GstWhepSourceLog) << "webrtcbin: adding the video transceiver failed";
        gst_object_unref(webrtc);
        return nullptr;
    }
    if (audio && !addTransceiver(webrtc, kAudioCaps)) {
        qCWarning(GstWhepSourceLog) << "webrtcbin: adding the audio transceiver failed; video only";
    }

    static std::atomic<quint64> s_nextId{1};
    auto shared = std::make_shared<Shared>(s_nextId.fetch_add(1));
    auto* const ctx = new ElementContext{shared};
    g_object_set_data_full(G_OBJECT(webrtc), kContextKey, ctx, destroyContext);

    (void) g_signal_connect(webrtc, "on-negotiation-needed", G_CALLBACK(onNegotiationNeeded), ctx);
    (void) g_signal_connect(webrtc, "notify::ice-gathering-state", G_CALLBACK(onGatheringState), ctx);
    (void) g_signal_connect(webrtc, "notify::ice-connection-state", G_CALLBACK(onIceConnectionState), ctx);
    (void) g_signal_connect(webrtc, "notify::connection-state", G_CALLBACK(onConnectionState), ctx);
    (void) g_signal_connect_after(webrtc, "pad-added", G_CALLBACK(onPadAdded), ctx);

    // MediaMTX takes user and password in Basic authorization; they stay out of the address and the log
    QByteArray authorization;
    if (!url.userName().isEmpty()) {
        authorization = QByteArrayLiteral("Basic ") +
                        (url.userName(QUrl::FullyDecoded) + QLatin1Char(':') + url.password(QUrl::FullyDecoded))
                            .toUtf8()
                            .toBase64();
    }

    auto* const weak = new GWeakRef;
    g_weak_ref_init(weak, webrtc);
    const bool trustCertificate = WebRtcTrust::trusts(uri);
    postToGui([shared, weak, endpoint, authorization, stream, routedIce, trustCertificate]() {
        sessions().insert(shared->id,
                          new Session(shared, weak, endpoint, authorization, stream, routedIce, trustCertificate));
    });

    qCInfo(GstWhepSourceLog).noquote() << "WHEP source for" << endpoint.toDisplayString() << "audio" << audio
                                       << "latency" << latencyMs << "ms";
    return webrtc;
}

}  // namespace GStreamer::Whep
