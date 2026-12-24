#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QUrl>

typedef struct _GstElement GstElement;

/// WebRTC video from a WHEP server (MediaMTX): http://<server>:8889/<path>/whep.
///
/// webrtcbin receives the stream; the signalling is the WHEP exchange over Qt network: the offer (receive only,
/// video and the camera audio, all ICE candidates in it, no trickle ICE) is POSTed as application/sdp, the answer
/// comes back with 201 and the session address in Location, which gets a DELETE when the element goes away.
/// An https server needs a valid certificate, unless the camera is set to trust the server's own (WebRtcTrust).
/// The source factory links the RTP pads of webrtcbin: H.264 to rtph264depay → h264parse, then the same decoder,
/// recording and window as the other sources; webrtcbin has its own jitter buffer, so none is added in front.
namespace GStreamer::Whep {

/// http(s) addresses (MediaMTX page or WHEP endpoint) and whep(s)://
bool isWhepUrl(const QString& uri);

/// Address the offer goes to: http(s), user and password removed, ending in /whep
QUrl endpointUrl(const QString& uri);

/// Short name of the stream for messages: the path without /whep ("front-sd")
QString streamName(const QString& uri);

/// A WHEP answer with its ICE candidates reduced to the server address of the request
struct AnswerCandidates
{
    QByteArray sdp;  ///< The answer to set; as it came when no candidate is on the host
    int total = 0;   ///< Candidates in the answer
    int onHost = 0;  ///< Of them on the host, the ones kept
};

/// MediaMTX lists a candidate for every interface of its machine: each WireGuard tunnel, the public address, IPv6.
/// webrtcbin checks them all, which can outlast the server's wait for the connection, and may pair with an
/// interface the stream should not take. Only the candidates on @p host, the address the WHEP request went to,
/// are kept. A @p host that is not an IP address, or that no candidate is on, leaves the answer as it came.
AnswerCandidates keepCandidatesOn(const QByteArray& sdp, const QString& host);

/// Makes the configured webrtcbin, named "source". Its src pads appear once media arrives ("pad-added").
/// @param audio offer to receive the camera audio as well (PCMU, PCMA, Opus)
/// @param dropLate late packets are dropped by the jitter buffer instead of waited for
GstElement* createSource(const QString& uri, bool audio, unsigned latencyMs, bool dropLate);

}  // namespace GStreamer::Whep
