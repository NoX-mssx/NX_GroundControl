#pragma once

#include <QtCore/QString>
#include <gst/gstelement.h>

namespace GStreamer::SourceFactory {

/// RTP jitter-buffer policy for sources that produce `application/x-rtp` caps.
/// Ignored for non-RTP sources (e.g. raw MPEG-TS over TCP).
enum class JitterBuffer
{
    None,           ///< No `rtpjitterbuffer` element; lowest latency, no reordering.
    DropOnLatency,  ///< `rtpjitterbuffer` with `drop-on-latency=TRUE`.
    Buffered,       ///< `rtpjitterbuffer` with `drop-on-latency=FALSE`.
};

/// Source-bin construction parameters. Defaults match the drone-GCS profile: 80 ms playout
/// latency with RFC 4588 retransmission, leaving ~3× the 20 ms rtx-delay for packet recovery.
/// Callers wanting sub-frame latency should use JitterBuffer::None.
struct Config
{
    JitterBuffer jitterBuffer = JitterBuffer::DropOnLatency;
    int latencyMs = 80;
    bool doRetransmission = true;
    /// Play the audio stream of an RTSP source. When false the audio stream is not requested at all.
    bool audio = false;
    /// Initial mute state of the audio branch; its `volume` element is named kAudioVolumeElementName.
    bool audioMuted = false;
    /// Buffer of an SRT source in ms; an address that sets latency= overrides it.
    int srtLatencyMs = 400;
    /// Jitter buffer of webrtcbin for a WebRTC (WHEP) source, in ms.
    int webrtcLatencyMs = 150;
    /// RTSP over UDP with TCP as fallback. When false the picture is carried inside the RTSP TCP connection.
    bool rtspUdp = false;
    /// RTSP: the jitter buffer drops what would make it longer than its latency, so a picture that cannot keep up
    /// does not fall further behind. Turn off when the picture is lined up by the camera's time stamps: with a
    /// camera clock that runs fast it would drop most frames there, and the catch-up reconnect would no longer see
    /// the lag. JitterBuffer::DropOnLatency drops regardless.
    bool rtspDropOnLatency = true;
};

/// Name of the `volume` element in the audio branch, for changing mute on a running pipeline.
inline constexpr const char* kAudioVolumeElementName = "qgc-audio-volume";

/// Name of the audio branch bin. Errors from inside it only disable the audio, never the video.
inline constexpr const char* kAudioBranchName = "qgc-audio-branch";

/// True when @p object is the audio branch or inside it.
bool isInAudioBranch(GstObject* object);

/// Build a source bin (`source` [+ `tsdemux`] [+ `rtpjitterbuffer`] + `parsebin`; for WebRTC
/// `webrtcbin` + `rtph264depay` + `h264parse` + `capsfilter`, with its `src` pad there from the start)
/// for `uri`. Supported schemes: rtsp/rtspt, tcp:// (MPEG-TS), udp:// (H.264 RTP),
/// udp265:// (H.265 RTP), mpegts:// (MPEG-TS over UDP), srt:// (MPEG-TS over SRT),
/// http(s):// and whep(s):// (WebRTC from a WHEP server, see GstWhepSource.h).
///
/// Ghost pads on the returned bin are wired lazily; for `rtspsrc`/`tsdemux`/`parsebin`
/// they appear only after upstream produces pads, so callers must connect any
/// downstream `pad-added` handlers before transitioning to PLAYING.
///
/// Returns the source bin or nullptr on failure.
GstElement* create(const QString& uri, const Config& config);

}  // namespace GStreamer::SourceFactory
