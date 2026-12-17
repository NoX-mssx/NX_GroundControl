#include "GstSourceFactory.h"

#include <QtCore/QByteArray>
#include <QtCore/QFile>
#include <QtCore/QUrl>
#include <gst/gst.h>
#include <gst/rtsp/gstrtsptransport.h>

#include "GStreamerHelpers.h"
#include "QGCLoggingCategory.h"
#ifdef QGC_GST_WHEP
#include "GstWhepSource.h"
#endif

QGC_LOGGING_CATEGORY(GstSourceFactoryLog, "Video.GStreamer.GstSourceFactory")

namespace {

constexpr guint64 kRtspTcpTimeoutUs = G_GUINT64_CONSTANT(5000000);
constexpr int kRtspRetry = 3;
constexpr int kUdpBufferSizeBytes = 8 * 1024 * 1024;

void configureH26xParser(GstElement* element)
{
    GstElementFactory* factory = gst_element_get_factory(element);
    if (!factory) {
        return;
    }

    const char* factoryName = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
    if ((g_strcmp0(factoryName, "h264parse") == 0) || (g_strcmp0(factoryName, "h265parse") == 0)) {
        // Recording can begin long after RTSP setup. Repeat codec parameter sets at every IDR so
        // the late-opened recording branch can construct MP4/MOV codec_data without relying on
        // the camera to resend its startup-only VPS/SPS/PPS or SPS/PPS.
        g_object_set(element, "config-interval", -1, nullptr);
    }
}

void configureAutopluggedParser([[maybe_unused]] GstBin* bin, [[maybe_unused]] GstBin* subBin, GstElement* element,
                                [[maybe_unused]] gpointer data)
{
    configureH26xParser(element);
}

// Older Linux/system GStreamer needs an autoplug-query caps filter to keep parsebin on byte-stream output.
#if defined(QGC_GST_ENABLE_LEGACY_PARSEBIN_CAPS_FILTER)
gboolean filterParserCaps([[maybe_unused]] GstElement* bin, [[maybe_unused]] GstPad* pad,
                          [[maybe_unused]] GstElement* element, GstQuery* query, [[maybe_unused]] gpointer data)
{
    if (GST_QUERY_TYPE(query) != GST_QUERY_CAPS) {
        return FALSE;
    }

    GstCaps* srcCaps;
    gst_query_parse_caps(query, &srcCaps);
    if (!srcCaps || gst_caps_is_any(srcCaps)) {
        return FALSE;
    }

    GstCaps* sinkCaps = nullptr;
    GstCaps* filter = nullptr;
    GstStructure* structure = gst_caps_get_structure(srcCaps, 0);
    if (gst_structure_has_name(structure, "video/x-h265")) {
        filter = gst_caps_from_string("video/x-h265");
        if (gst_caps_can_intersect(srcCaps, filter)) {
            sinkCaps = gst_caps_from_string("video/x-h265,stream-format=hvc1");
        }
        gst_clear_caps(&filter);
    } else if (gst_structure_has_name(structure, "video/x-h264")) {
        filter = gst_caps_from_string("video/x-h264");
        if (gst_caps_can_intersect(srcCaps, filter)) {
            sinkCaps = gst_caps_from_string("video/x-h264,stream-format=avc");
        }
        gst_clear_caps(&filter);
    }

    if (sinkCaps) {
        gst_query_set_caps_result(query, sinkCaps);
        gst_clear_caps(&sinkCaps);
        return TRUE;
    }

    return FALSE;
}
#endif

void wrapWithGhostPad(GstElement* element, GstPad* pad, [[maybe_unused]] gpointer data)
{
    gchar* name = gst_pad_get_name(pad);
    if (!name) {
        qCCritical(GstSourceFactoryLog) << "gst_pad_get_name() failed";
        return;
    }

    GstPad* ghostpad = gst_ghost_pad_new(name, pad);
    if (!ghostpad) {
        qCCritical(GstSourceFactoryLog) << "gst_ghost_pad_new() failed";
        g_clear_pointer(&name, g_free);
        return;
    }

    g_clear_pointer(&name, g_free);

    (void) gst_pad_set_active(ghostpad, TRUE);

    // gst_object_get_parent takes a ref (GST_ELEMENT_PARENT does not) — guards against a
    // concurrent bin teardown finalizing the parent before gst_element_add_pad.
    GstObject* parent = gst_object_get_parent(GST_OBJECT(element));
    if (parent) {
        if (!gst_element_add_pad(GST_ELEMENT(parent), ghostpad)) {
            qCCritical(GstSourceFactoryLog) << "gst_element_add_pad() failed";
            // add_pad only sinks the ghost pad's floating ref on success; release it on failure.
            gst_object_unref(ghostpad);
        }
        gst_object_unref(parent);
    } else {
        qCWarning(GstSourceFactoryLog) << "wrapWithGhostPad: element has no parent — bin already torn down?";
        gst_object_unref(ghostpad);
    }
}

gboolean padProbe([[maybe_unused]] GstElement* element, GstPad* pad, gpointer user_data)
{
    int* probeRes = static_cast<int*>(user_data);
    *probeRes |= 1;

    GstCaps* filter = gst_caps_from_string("application/x-rtp");
    if (filter) {
        GstCaps* caps = gst_pad_query_caps(pad, nullptr);
        if (caps) {
            if (!gst_caps_is_any(caps) && gst_caps_can_intersect(caps, filter)) {
                *probeRes |= 2;
            }

            gst_clear_caps(&caps);
        }

        gst_clear_caps(&filter);
    }

    return TRUE;
}

bool addStaticGhostPad(GstElement* element)
{
    GstPad* srcPad = gst_element_get_static_pad(element, "src");
    if (!srcPad) {
        qCCritical(GstSourceFactoryLog) << "gst_element_get_static_pad('src') failed";
        return false;
    }

    wrapWithGhostPad(element, srcPad, nullptr);
    gst_object_unref(srcPad);
    return true;
}

bool validPort(int port)
{
    return port > 0 && port <= 65535;
}

}  // namespace

namespace GStreamer::SourceFactory {

bool isInAudioBranch(GstObject* object)
{
    for (GstObject* current = object ? GST_OBJECT(gst_object_ref(object)) : nullptr; current;) {
        const bool match = g_strcmp0(GST_OBJECT_NAME(current), kAudioBranchName) == 0;
        if (match) {
            // Mark the branch so its pad probe drops audio from now on.
            g_object_set_data(G_OBJECT(current), "qgc-audio-failed", GINT_TO_POINTER(1));
        }
        GstObject* parent = gst_object_get_parent(current);
        gst_object_unref(current);
        if (match) {
            if (parent) {
                gst_object_unref(parent);
            }
            return true;
        }
        current = parent;
    }
    return false;
}

namespace {

// Shared by the static and dynamic (pad-added) link paths so both apply the identical jitter-buffer
// policy. rtx-delay/rtx-max-retries are fixed (not auto) so RF-link recovery is predictable.
void configureJitterBuffer(GstElement* buffer, const Config& config, guint latencyMs)
{
    g_object_set(buffer, "latency", latencyMs, "do-lost", TRUE, "do-retransmission",
                 config.doRetransmission ? TRUE : FALSE, "drop-on-latency",
                 config.jitterBuffer == JitterBuffer::DropOnLatency ? TRUE : FALSE, nullptr);
    if (config.doRetransmission) {
        // Fixed 25 ms rtx-delay + single retry: bounded recovery latency over a lossy RF link,
        // instead of the auto(-1) heuristic that can stack retries and balloon playout latency.
        g_object_set(buffer, "rtx-delay", 25, "rtx-max-retries", 1, nullptr);
    }
}

// Heap-owned context for the dynamic (pad-added) link path; freed when @binParser is finalized.
struct DynamicLinkContext
{
    GstElement* binParser;
    Config config;
    guint latencyMs;
    bool allowJitterBuffer;  // false for RTSP and WebRTC (rtspsrc and webrtcbin have their own jitterbuffer)
};

// First elements of an audio branch: what takes the pad (its sink is the branch's input) and what follows it
struct AudioDecoding
{
    const char* head = "decodebin";
    const char* tail = nullptr;
};

// Plays an audio pad of the source (RTP from RTSP, or an elementary stream such as AAC from tsdemux
// for SRT/MPEG-TS): decode, convert and send to the default audio device. @p decoding is decodebin unless the
// format is known (WebRTC).
// The branch never holds the video back: it does not sync to the clock and keeps its own state
// changes to itself, so a silent or broken audio stream cannot stall the pipeline.
void linkAudioPad(GstPad* pad, const DynamicLinkContext& ctx, const AudioDecoding& decoding = {})
{
    GstElement* bin = GST_ELEMENT(gst_object_get_parent(GST_OBJECT(ctx.binParser)));
    if (!bin) {
        return;
    }

    {
        GstCaps* audioCaps = gst_pad_get_current_caps(pad);
        if (!audioCaps) {
            audioCaps = gst_pad_query_caps(pad, nullptr);
        }
        gchar* capsText = audioCaps ? gst_caps_to_string(audioCaps) : nullptr;
        qCInfo(GstSourceFactoryLog) << "camera audio stream:" << (capsText ? capsText : "unknown format");
        g_free(capsText);
        gst_clear_caps(&audioCaps);
    }

    // One audio branch per source; a stream with several audio tracks plays the first.
    if (GstElement* existing = gst_bin_get_by_name(GST_BIN(bin), kAudioBranchName)) {
        gst_object_unref(existing);
        gst_object_unref(bin);
        return;
    }

    static constexpr const char* kAudioDecoderName = "qgc-audio-decoder";
    QByteArray description = QByteArray(decoding.head) + QByteArrayLiteral(" name=") + kAudioDecoderName;
    if (decoding.tail) {
        description += QByteArrayLiteral(" ! ") + decoding.tail;
    }
    description += QByteArrayLiteral(" ! audioconvert ! audioresample ! volume name=") + kAudioVolumeElementName +
                   QByteArrayLiteral(" ! autoaudiosink sync=false");
    GError* error = nullptr;
    GstElement* audioBin = gst_parse_bin_from_description(description.constData(), FALSE, &error);
    if (!audioBin) {
        qCWarning(GstSourceFactoryLog) << "audio branch creation failed:" << (error ? error->message : "unknown error");
        g_clear_error(&error);
        gst_object_unref(bin);
        return;
    }
    g_clear_error(&error);

    // The branch's input is its first element. Letting the parser ghost the unlinked pads would pick audioconvert's
    // sink instead with decodebin (decodebin's output only links once its pad appears), and the branch would then
    // refuse every encoded stream (AAC from SRT, G.711 RTP from RTSP) with "no common format".
    bool hasInput = false;
    if (GstElement* decoder = gst_bin_get_by_name(GST_BIN(audioBin), kAudioDecoderName)) {
        if (GstPad* decoderSink = gst_element_get_static_pad(decoder, "sink")) {
            GstPad* ghost = gst_ghost_pad_new("sink", decoderSink);
            hasInput = ghost && gst_element_add_pad(audioBin, ghost);
            if (ghost && !hasInput) {
                gst_object_unref(ghost);
            }
            gst_object_unref(decoderSink);
        }
        gst_object_unref(decoder);
    }
    if (!hasInput) {
        qCWarning(GstSourceFactoryLog) << "audio branch has no input; continuing without audio";
        gst_object_unref(audioBin);
        gst_object_unref(bin);
        return;
    }

    g_object_set(audioBin, "async-handling", TRUE, nullptr);
    (void) gst_object_set_name(GST_OBJECT(audioBin), kAudioBranchName);
    if (GstElement* volume = gst_bin_get_by_name(GST_BIN(audioBin), kAudioVolumeElementName)) {
        g_object_set(volume, "mute", ctx.config.audioMuted ? TRUE : FALSE, nullptr);
        gst_object_unref(volume);
    }

    if (!gst_bin_add(GST_BIN(bin), audioBin)) {
        qCWarning(GstSourceFactoryLog) << "gst_bin_add(audio branch) failed";
        gst_object_unref(audioBin);
        gst_object_unref(bin);
        return;
    }

    // Once the branch has failed (see isInAudioBranch), its buffers are dropped here so the failure
    // cannot travel back up the source and stop the video.
    (void) gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER,
                             [](GstPad*, GstPadProbeInfo*, gpointer branch) -> GstPadProbeReturn {
                                 return g_object_get_data(G_OBJECT(branch), "qgc-audio-failed") ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
                             },
                             gst_object_ref(audioBin), [](gpointer branch) { gst_object_unref(branch); });

    GstPad* sinkPad = gst_element_get_static_pad(audioBin, "sink");
    const GstPadLinkReturn linkResult = sinkPad ? gst_pad_link(pad, sinkPad) : GST_PAD_LINK_REFUSED;
    const bool linked = (linkResult == GST_PAD_LINK_OK) && gst_element_sync_state_with_parent(audioBin);
    if (sinkPad) {
        gst_object_unref(sinkPad);
    }
    if (!linked) {
        qCWarning(GstSourceFactoryLog) << "audio branch link failed (" << gst_pad_link_get_name(linkResult)
                                       << "); continuing without audio";
        (void) gst_element_set_state(audioBin, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(bin), audioBin);
    }

    gst_object_unref(bin);
}

// rtspsrc "select-stream": @p user_data carries whether audio is wanted. Streams that are neither
// video nor wanted audio (camera metadata, unused audio) are not set up, which also saves their bandwidth.
gboolean selectRtspStream([[maybe_unused]] GstElement* rtspsrc, [[maybe_unused]] guint streamIndex, GstCaps* caps,
                          gpointer user_data)
{
    const bool wantAudio = GPOINTER_TO_INT(user_data) != 0;
    const GstStructure* st = (caps && (gst_caps_get_size(caps) > 0)) ? gst_caps_get_structure(caps, 0) : nullptr;
    const gchar* media = st ? gst_structure_get_string(st, "media") : nullptr;
    if (!media || g_str_equal(media, "video")) {
        return TRUE;
    }
    return (wantAudio && g_str_equal(media, "audio")) ? TRUE : FALSE;
}

void linkPad(GstElement* element, GstPad* pad, gpointer data)
{
    const auto* ctx = static_cast<const DynamicLinkContext*>(data);

    // tsdemux fires pad-added for audio/data pads too; video goes to the parser, wanted audio to the
    // audio branch, anything else is left unlinked.
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC) {
        return;
    }

    bool isVideo = false;
    bool isRtp = false;
    bool isRtpAudio = false;
    bool isAudio = false;   // elementary audio stream, e.g. AAC from tsdemux
    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (!caps) {
        caps = gst_pad_query_caps(pad, nullptr);
    }
    if (caps) {
        const guint n = gst_caps_get_size(caps);
        for (guint i = 0; i < n; ++i) {
            const GstStructure* st = gst_caps_get_structure(caps, i);
            const gchar* sname = gst_structure_get_name(st);
            if (!sname) {
                continue;
            }
            if (g_str_has_prefix(sname, "video/")) {
                isVideo = true;
            } else if (g_str_has_prefix(sname, "audio/")) {
                isAudio = true;
            } else if (g_str_equal(sname, "application/x-rtp")) {
                // An RTSP source also exposes audio and metadata streams as RTP pads; only the video
                // one may reach the parser. RTP without a media field is taken to be video.
                const gchar* media = gst_structure_get_string(st, "media");
                if (!media || g_str_equal(media, "video")) {
                    isRtp = true;
                    isVideo = true;
                } else if (g_str_equal(media, "audio")) {
                    isRtpAudio = true;
                }
            }
        }
        gst_clear_caps(&caps);
    }
    if ((isRtpAudio || isAudio) && !isVideo) {
        if (ctx->config.audio) {
            linkAudioPad(pad, *ctx);
        }
        return;
    }
    if (!isVideo) {
        return;
    }

    // Link only the first matching video pad. A second pad-added (duplicate RTP pad, or a later
    // tsdemux elementary stream) must not stack a second jitterbuffer or re-link an occupied sink.
    if (GstPad* parserSink = gst_element_get_static_pad(ctx->binParser, "sink")) {
        const gboolean alreadyLinked = gst_pad_is_linked(parserSink);
        gst_object_unref(parserSink);
        if (alreadyLinked) {
            return;
        }
    }

    // Insert a jitterbuffer ahead of the parser for RTP pads on non-RTSP dynamic sources, matching the
    // static path's policy. RTSP is excluded: rtspsrc owns an internal jitterbuffer
    // (no double-buffering).
    GstElement* downstream = ctx->binParser;
    GstElement* dynamicBuffer = nullptr;
    const auto removeDynamicBuffer = [&dynamicBuffer] {
        if (!dynamicBuffer) {
            return;
        }

        GstObject* parent = gst_object_get_parent(GST_OBJECT(dynamicBuffer));
        if (parent) {
            gst_bin_remove(GST_BIN(parent), dynamicBuffer);
            gst_object_unref(parent);
        }
        dynamicBuffer = nullptr;
    };

    if (isRtp && ctx->allowJitterBuffer && (ctx->config.jitterBuffer != JitterBuffer::None)) {
        GstElement* bin = GST_ELEMENT(gst_object_get_parent(GST_OBJECT(ctx->binParser)));
        if (bin) {
            GstElement* buffer = gst_element_factory_make("rtpjitterbuffer", nullptr);
            if (buffer && gst_bin_add(GST_BIN(bin), buffer)) {
                configureJitterBuffer(buffer, ctx->config, ctx->latencyMs);
                if (gst_element_sync_state_with_parent(buffer) && gst_element_link(buffer, ctx->binParser)) {
                    downstream = buffer;
                    dynamicBuffer = buffer;
                } else {
                    qCWarning(GstSourceFactoryLog)
                        << "dynamic rtpjitterbuffer link/sync failed; linking pad straight to parser";
                    gst_bin_remove(GST_BIN(bin), buffer);
                    buffer = nullptr;
                }
            } else {
                qCWarning(GstSourceFactoryLog) << "dynamic rtpjitterbuffer create/add failed; skipping jitter buffer";
                if (buffer) {
                    gst_object_unref(buffer);
                }
            }
            gst_object_unref(bin);
        }
    }

    gchar* name = gst_pad_get_name(pad);
    if (!name) {
        qCWarning(GstSourceFactoryLog) << "gst_pad_get_name() failed";
        removeDynamicBuffer();
        return;
    }

    if (!gst_element_link_pads(element, name, downstream, "sink")) {
        qCWarning(GstSourceFactoryLog) << "gst_element_link_pads() failed for" << name;
        removeDynamicBuffer();
    }

    g_clear_pointer(&name, g_free);
}

#ifdef QGC_GST_WHEP
// Gives @p pad a fakesink in the bin of @p sibling: its data is dropped instead of stopping the source
bool parkPad(GstPad* pad, GstElement* sibling)
{
    GstElement* bin = GST_ELEMENT(gst_object_get_parent(GST_OBJECT(sibling)));
    if (!bin) {
        return false;
    }
    bool parked = false;
    GstElement* sink = gst_element_factory_make("fakesink", nullptr);
    if (sink) {
        g_object_set(sink, "sync", FALSE, "async", FALSE, nullptr);
        if (gst_bin_add(GST_BIN(bin), sink)) {
            (void) gst_element_sync_state_with_parent(sink);
            GstPad* sinkPad = gst_element_get_static_pad(sink, "sink");
            parked = sinkPad && (gst_pad_link(pad, sinkPad) == GST_PAD_LINK_OK);
            gst_clear_object(&sinkPad);
        } else {
            gst_object_unref(sink);
        }
    }
    gst_object_unref(bin);
    return parked;
}

// The camera audio a WebRTC answer may carry (the offer asks for these), by RTP encoding name
AudioDecoding whepAudioDecoding(const gchar* encoding)
{
    if (!encoding) {
        return {nullptr, nullptr};
    }
    if (g_ascii_strcasecmp(encoding, "OPUS") == 0) {
        return {"rtpopusdepay", "opusdec"};
    }
    if (g_ascii_strcasecmp(encoding, "PCMU") == 0) {
        return {"rtppcmudepay", "mulawdec"};
    }
    if (g_ascii_strcasecmp(encoding, "PCMA") == 0) {
        return {"rtppcmadepay", "alawdec"};
    }
    return {nullptr, nullptr};
}

// H.265 over WebRTC (a server whose camera sends H.265): rtph265depay → h265parse → H.265 byte-stream, made when the
// pad comes. The bin's output pad, made up front for the H.264 chain, is pointed at it before any data flows, so the
// decoder downstream (decodebin3) gets H.265 from the first caps on. Once per bin; the H.264 chain stays unused.
bool linkWhepH265Pad(GstPad* pad, GstElement* h264Depay)
{
    GstElement* const bin = GST_ELEMENT(gst_element_get_parent(h264Depay));
    if (!bin) {
        return false;
    }
    bool linked = false;
    GstPad* output = gst_element_get_static_pad(bin, "src");
    GstPad* h264Sink = gst_element_get_static_pad(h264Depay, "sink");
    const bool free = output && GST_IS_GHOST_PAD(output) && h264Sink && !gst_pad_is_linked(h264Sink) &&
                      !g_object_get_data(G_OBJECT(bin), "qgc-whep-h265");
    GstElement* depay = free ? gst_element_factory_make("rtph265depay", nullptr) : nullptr;
    GstElement* parser = free ? gst_element_factory_make("h265parse", nullptr) : nullptr;
    GstElement* filter = free ? gst_element_factory_make("capsfilter", nullptr) : nullptr;
    if (depay && parser && filter) {
        g_object_set(parser, "config-interval", -1, nullptr);
        GstCaps* caps = gst_caps_from_string("video/x-h265,stream-format=byte-stream,alignment=au");
        g_object_set(filter, "caps", caps, nullptr);
        gst_clear_caps(&caps);
        g_object_set_data(G_OBJECT(bin), "qgc-whep-h265", GINT_TO_POINTER(1));
        gst_bin_add_many(GST_BIN(bin), depay, parser, filter, nullptr);
        if (gst_element_link_many(depay, parser, filter, nullptr)) {
            (void) gst_element_sync_state_with_parent(filter);
            (void) gst_element_sync_state_with_parent(parser);
            (void) gst_element_sync_state_with_parent(depay);
            GstPad* filterSrc = gst_element_get_static_pad(filter, "src");
            GstPad* depaySink = gst_element_get_static_pad(depay, "sink");
            linked = filterSrc && depaySink && gst_ghost_pad_set_target(GST_GHOST_PAD(output), filterSrc) &&
                     (gst_pad_link(pad, depaySink) == GST_PAD_LINK_OK);
            gst_clear_object(&filterSrc);
            gst_clear_object(&depaySink);
        } else {
            qCCritical(GstSourceFactoryLog) << "gst_element_link_many(rtph265depay, h265parse, capsfilter) failed";
        }
    } else {
        // Not added to the bin: dropped here
        gst_clear_object(&depay);
        gst_clear_object(&parser);
        gst_clear_object(&filter);
        if (free) {
            qCCritical(GstSourceFactoryLog) << "WHEP H.265 chain: rtph265depay, h265parse or capsfilter missing";
        }
    }
    gst_clear_object(&h264Sink);
    gst_clear_object(&output);
    gst_object_unref(bin);
    return linked;
}

// webrtcbin "pad-added". Each pad is linked as it appears, since data on an unlinked pad stops webrtcbin's stream
// with "Internal data stream error" (not-linked): H.264 video to the video chain, H.265 video to a chain made for it,
// Opus and G.711 audio to the audio branch when the camera audio is on, and anything else to a fakesink (a second
// video pad, audio that is off or of another format, a pad without media).
void linkWhepPad([[maybe_unused]] GstElement* webrtc, GstPad* pad, gpointer data)
{
    const auto* ctx = static_cast<const DynamicLinkContext*>(data);
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC) {
        return;
    }

    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (!caps) {
        caps = gst_pad_query_caps(pad, nullptr);
    }
    const GstStructure* rtp =
        (caps && !gst_caps_is_any(caps) && (gst_caps_get_size(caps) > 0)) ? gst_caps_get_structure(caps, 0) : nullptr;
    const gchar* media = rtp ? gst_structure_get_string(rtp, "media") : nullptr;
    const gchar* encoding = rtp ? gst_structure_get_string(rtp, "encoding-name") : nullptr;
    gint payload = -1;
    if (rtp) {
        (void) gst_structure_get_int(rtp, "payload", &payload);
    }
    // The pad's caps can list several formats before the first packet; only one names the format for certain
    const bool knownFormat = caps && (gst_caps_get_size(caps) == 1);

    const char* target = nullptr;
    if ((g_strcmp0(media, "video") == 0) && (g_ascii_strcasecmp(encoding ? encoding : "", "H264") == 0)) {
        GstPad* depaySink = gst_element_get_static_pad(ctx->binParser, "sink");
        if (depaySink && !gst_pad_is_linked(depaySink) && (gst_pad_link(pad, depaySink) == GST_PAD_LINK_OK)) {
            target = "H.264 video chain";
        }
        gst_clear_object(&depaySink);
    } else if ((g_strcmp0(media, "video") == 0) && (g_ascii_strcasecmp(encoding ? encoding : "", "H265") == 0)) {
        if (linkWhepH265Pad(pad, ctx->binParser)) {
            target = "H.265 video chain";
        }
    } else if ((g_strcmp0(media, "audio") == 0) && ctx->config.audio && knownFormat) {
        const AudioDecoding decoding = whepAudioDecoding(encoding);
        if (decoding.head) {
            linkAudioPad(pad, *ctx, decoding);
            if (gst_pad_is_linked(pad)) {
                target = decoding.tail;
            }
        }
    }
    if (!target) {
        target = parkPad(pad, ctx->binParser) ? "fakesink" : "nothing: fakesink failed";
    }

    gchar* const name = gst_pad_get_name(pad);
    qCWarning(GstSourceFactoryLog).noquote()
        << QStringLiteral("WHEP pad %1: %2 %3 payload %4 -> %5")
               .arg(QString::fromUtf8(name), QString::fromUtf8(media ? media : "no media"),
                    QString::fromUtf8(encoding ? encoding : "?"))
               .arg(payload)
               .arg(QString::fromUtf8(target));
    g_free(name);
    gst_clear_caps(&caps);
}

// WebRTC (WHEP) video: rtph264depay → h264parse → H.264 byte-stream in whole access units. Built up front, so the
// bin's output pad is there from the start and never changes (parsebin plugs its chain only once data comes and can
// put out a new pad later). The parser repeats SPS/PPS at every IDR; only the format is fixed in the caps, the
// profile, level and frame size come from the stream. webrtcbin's pads are linked by linkWhepPad.
bool linkWhepToVideoChain(GstElement* bin, GstElement* webrtc, const Config& config)
{
    GstElement* depay = gst_element_factory_make("rtph264depay", nullptr);
    GstElement* parser = gst_element_factory_make("h264parse", nullptr);
    GstElement* filter = gst_element_factory_make("capsfilter", nullptr);
    if (!depay || !parser || !filter) {
        qCCritical(GstSourceFactoryLog) << "WHEP video chain: rtph264depay, h264parse or capsfilter missing";
        gst_clear_object(&depay);
        gst_clear_object(&parser);
        gst_clear_object(&filter);
        return false;
    }
    g_object_set(parser, "config-interval", -1, nullptr);
    GstCaps* caps = gst_caps_from_string("video/x-h264,stream-format=byte-stream,alignment=au");
    g_object_set(filter, "caps", caps, nullptr);
    gst_clear_caps(&caps);

    // bin owns them from here on; a failure below is cleaned up by the caller's bin teardown
    gst_bin_add_many(GST_BIN(bin), depay, parser, filter, nullptr);
    if (!gst_element_link_many(depay, parser, filter, nullptr)) {
        qCCritical(GstSourceFactoryLog) << "gst_element_link_many(rtph264depay, h264parse, capsfilter) failed";
        return false;
    }
    if (!addStaticGhostPad(filter)) {
        return false;
    }

    auto* ctx = new DynamicLinkContext{depay, config, 0, false};
    g_object_set_data_full(G_OBJECT(depay), "qgc-dynamic-link-ctx", ctx,
                           [](gpointer p) { delete static_cast<DynamicLinkContext*>(p); });
    (void) g_signal_connect(webrtc, "pad-added", G_CALLBACK(linkWhepPad), ctx);
    return true;
}
#endif

// Each build* helper makes and configures the source element for one scheme family, logs the
// specific failure, and returns the owning element (or nullptr). create() owns it from here on.

GstElement* buildRtspSource(const QString& uri, const QUrl& sourceUrl, const Config& config, guint latencyMs)
{
    if (!GStreamer::isValidRtspUri(uri.toUtf8().constData())) {
        qCCritical(GstSourceFactoryLog) << "Invalid RTSP URI:" << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    GstElement* source = gst_element_factory_make("rtspsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtspsrc') failed";
        return nullptr;
    }

    QUrl cleanUrl(sourceUrl);
    cleanUrl.setUserInfo(QString());
    const QByteArray cleanLocation = cleanUrl.toEncoded();

    // NX: RTP is interleaved in the RTSP TCP connection. Over WireGuard and Starlink, RTP over UDP loses
    // packets of large key frames, which shows as grey flashes; TCP delivers them, at a little latency.
    const GstRTSPLowerTrans kRtspProtocols = config.rtspUdp
        ? static_cast<GstRTSPLowerTrans>(GST_RTSP_LOWER_TRANS_UDP | GST_RTSP_LOWER_TRANS_UDP_MCAST | GST_RTSP_LOWER_TRANS_TCP)
        : GST_RTSP_LOWER_TRANS_TCP;

    // do-retransmission forwards to rtspsrc's internal rtpjitterbuffer (added 1.6).
    // NX: the jitter buffer holds no more than its latency (Config::rtspDropOnLatency): what would make it longer is
    // dropped. Over TCP nothing is lost on the way, so it only fills when the picture cannot keep up, and without the
    // cap the picture would stay that far behind. A dropped packet shows as a damaged picture until the next key frame.
    const gboolean dropOnLatency =
        (config.rtspDropOnLatency || (config.jitterBuffer == JitterBuffer::DropOnLatency)) ? TRUE : FALSE;
    g_object_set(source, "location", cleanLocation.constData(), "latency", latencyMs, "do-rtcp", TRUE,
                 "do-retransmission", config.doRetransmission ? TRUE : FALSE, "tcp-timeout", kRtspTcpTimeoutUs,
                 "udp-reconnect", TRUE, "drop-on-latency", dropOnLatency, "retry", kRtspRetry, "protocols",
                 kRtspProtocols, nullptr);

    (void) g_signal_connect(source, "select-stream", G_CALLBACK(selectRtspStream), GINT_TO_POINTER(config.audio ? 1 : 0));

    const QString rtspUser = sourceUrl.userName(QUrl::FullyDecoded);
    const QString rtspPassword = sourceUrl.password(QUrl::FullyDecoded);
    if (!rtspUser.isEmpty()) {
        g_object_set(source, "user-id", rtspUser.toUtf8().constData(), "user-pw",
                     rtspPassword.toUtf8().constData(), nullptr);
    }
    return source;
}

GstElement* buildTcpSource(const QUrl& sourceUrl)
{
    const int port = sourceUrl.port();
    if (!validPort(port)) {
        qCCritical(GstSourceFactoryLog) << "Invalid TCP port" << port << "in" << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }
    const QString host = sourceUrl.host();
    if (host.isEmpty()) {
        qCCritical(GstSourceFactoryLog) << "Missing host in TCP URI" << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    GstElement* source = gst_element_factory_make("tcpclientsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('tcpclientsrc') failed";
        return nullptr;
    }

    g_object_set(source, "host", host.toUtf8().constData(), "port", static_cast<int>(port), nullptr);
    return source;
}

// SRT carries MPEG-TS. The whole URL goes to srtsrc unchanged, so mode, latency, streamid and
// passphrase are set as URL query parameters, as in any other SRT client.
GstElement* buildSrtSource(const QUrl& sourceUrl, guint latencyMs)
{
    if (sourceUrl.host().isEmpty() || !validPort(sourceUrl.port())) {
        qCCritical(GstSourceFactoryLog) << "Invalid SRT URI" << sourceUrl.toDisplayString(QUrl::RemoveQuery);
        return nullptr;
    }

    GstElement* source = gst_element_factory_make("srtsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('srtsrc') failed";
        return nullptr;
    }

    // Applied first so that a latency given in the URL wins over the application setting.
    if (latencyMs > 0) {
        g_object_set(source, "latency", latencyMs, nullptr);
    }
    // auto-reconnect makes the source survive a link dropout instead of posting EOS.
    g_object_set(source, "uri", sourceUrl.toEncoded().constData(), "wait-for-connection", FALSE,
                 "auto-reconnect", TRUE, "do-timestamp", TRUE, nullptr);
    return source;
}

GstElement* buildUdpSource(const QUrl& sourceUrl, bool isUdpH264, bool isUdpH265)
{
    const int port = sourceUrl.port();
    if (!validPort(port)) {
        qCCritical(GstSourceFactoryLog) << "Invalid UDP port" << port << "in" << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    GstElement* source = gst_element_factory_make("udpsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('udpsrc') failed";
        return nullptr;
    }

    // Normalize udp265:///mpegts:// to udp:// for udpsrc, preserving query params.
    QUrl udpUrl(sourceUrl);
    udpUrl.setScheme(QStringLiteral("udp"));
    udpUrl.setUserInfo(QString());
    const QByteArray udpUri = udpUrl.toEncoded();

    // SO_RCVBUF above net.core.rmem_max needs CAP_NET_ADMIN; without it gstudpsrc fails with EPERM
    // (scary warning) then clamps. Request the kernel-permitted max instead (Linux/Android only).
    int udpBufferSize = kUdpBufferSizeBytes;
#ifdef Q_OS_LINUX
    // rmem_max is a boot-time sysctl; parse once and cache (0 = unreadable, leave request unclamped).
    static const int s_rmemMax = [] {
        QFile rmemMaxFile(QStringLiteral("/proc/sys/net/core/rmem_max"));
        if (rmemMaxFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            bool ok = false;
            const int sysMax = rmemMaxFile.readAll().trimmed().toInt(&ok);
            if (ok && (sysMax > 0)) {
                return sysMax;
            }
        }
        return 0;
    }();
    if ((s_rmemMax > 0) && (s_rmemMax < udpBufferSize)) {
        qCDebug(GstSourceFactoryLog) << "Clamping UDP buffer-size from" << udpBufferSize << "to net.core.rmem_max"
                                     << s_rmemMax;
        udpBufferSize = s_rmemMax;
    }
#endif
    g_object_set(source, "uri", udpUri.constData(), "buffer-size", udpBufferSize, nullptr);

    GstCaps* caps = nullptr;
    if (isUdpH264) {
        caps = gst_caps_from_string(
            "application/x-rtp, media=(string)video, clock-rate=(int)90000, encoding-name=(string)H264");
    } else if (isUdpH265) {
        caps = gst_caps_from_string(
            "application/x-rtp, media=(string)video, clock-rate=(int)90000, encoding-name=(string)H265");
    }

    if ((isUdpH264 || isUdpH265) && !caps) {
        qCCritical(GstSourceFactoryLog) << "gst_caps_from_string() failed";
        gst_object_unref(source);
        return nullptr;
    }

    if (caps) {
        g_object_set(source, "caps", caps, nullptr);
        gst_clear_caps(&caps);
    }
    return source;
}

// Wire upstream → (optional rtpjitterbuffer) → binParser, topology chosen by RTP probe (MPEG-TS
// links via pad-added). Created elements join @p bin; returns false (logged) on failure.
// @p ownJitterBuffer: the source buffers RTP itself (rtspsrc), so none is added.
bool linkSourceToParser(GstElement* bin, GstElement* upstream, GstElement* binParser, const Config& config,
                        guint latencyMs, bool isMpegTs, bool ownJitterBuffer)
{
    // MPEG-TS exposes elementary streams via tsdemux dynamic src pads (none at NULL state) and
    // isn't raw RTP, so skip the RTP probe and link via pad-added when the video pad appears.
    int probeRes = 0;
    if (!isMpegTs) {
        (void) gst_element_foreach_src_pad(upstream, padProbe, &probeRes);
    }

    if (probeRes & 1) {
        if ((probeRes & 2) && config.jitterBuffer != JitterBuffer::None) {
            GstElement* buffer = gst_element_factory_make("rtpjitterbuffer", nullptr);
            if (!buffer) {
                qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtpjitterbuffer') failed";
                return false;
            }

            configureJitterBuffer(buffer, config, latencyMs);

            if (!gst_bin_add(GST_BIN(bin), buffer)) {
                qCCritical(GstSourceFactoryLog) << "gst_bin_add(rtpjitterbuffer) failed";
                gst_object_unref(buffer);
                return false;
            }
            // bin owns buffer now; a link failure below is cleaned up via the caller's bin teardown.
            if (!gst_element_link_many(upstream, buffer, binParser, nullptr)) {
                qCCritical(GstSourceFactoryLog) << "gst_element_link_many(source, rtpjitterbuffer, parser) failed";
                return false;
            }
        } else {
            if (!gst_element_link(upstream, binParser)) {
                qCCritical(GstSourceFactoryLog) << "gst_element_link(source, parser) failed";
                return false;
            }
        }
    } else {
        // linkPad applies the jitter-buffer policy itself when an application/x-rtp pad appears on a
        // non-RTSP source. Context lifetime is tied to binParser (freed on its finalize).
        auto* ctx = new DynamicLinkContext{binParser, config, latencyMs, !ownJitterBuffer};
        g_object_set_data_full(G_OBJECT(binParser), "qgc-dynamic-link-ctx", ctx,
                               [](gpointer p) { delete static_cast<DynamicLinkContext*>(p); });
        (void) g_signal_connect(upstream, "pad-added", G_CALLBACK(linkPad), ctx);
    }

    // pad-added fires on the streaming thread after create() returns the NULL-state bin, so it
    // can't race construction; wrapWithGhostPad ref-checks the parent against teardown.
    (void) g_signal_connect(binParser, "pad-added", G_CALLBACK(wrapWithGhostPad), nullptr);
    return true;
}

bool linkUdpRtpToDepayAndParser(GstElement* bin, GstElement* source, GstElement* depay, GstElement* parser,
                                const Config& config, guint latencyMs)
{
    if (config.jitterBuffer == JitterBuffer::None) {
        if (!gst_element_link_many(source, depay, parser, nullptr)) {
            qCCritical(GstSourceFactoryLog) << "gst_element_link_many(source, depay, parser) failed";
            return false;
        }
        return true;
    }

    GstElement* buffer = gst_element_factory_make("rtpjitterbuffer", nullptr);
    if (!buffer) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtpjitterbuffer') failed";
        return false;
    }

    configureJitterBuffer(buffer, config, latencyMs);

    if (!gst_bin_add(GST_BIN(bin), buffer)) {
        qCCritical(GstSourceFactoryLog) << "gst_bin_add(rtpjitterbuffer) failed";
        gst_object_unref(buffer);
        return false;
    }

    if (!gst_element_link_many(source, buffer, depay, parser, nullptr)) {
        qCCritical(GstSourceFactoryLog) << "gst_element_link_many(source, rtpjitterbuffer, depay, parser) failed";
        return false;
    }

    return true;
}

}  // namespace

GstElement* create(const QString& uri, const Config& config)
{
    if (uri.isEmpty()) {
        qCCritical(GstSourceFactoryLog) << "Failed because URI is not specified";
        return nullptr;
    }

    const guint latencyMs = (config.latencyMs < 0) ? 0u : static_cast<guint>(config.latencyMs);

    const QUrl sourceUrl(uri);
    const QString scheme = sourceUrl.scheme().toLower();

    const bool isRtsp = scheme.startsWith(QLatin1String("rtsp"));
    const bool isUdpH264 = (scheme == QLatin1String("udp"));
    const bool isUdpH265 = (scheme == QLatin1String("udp265"));
    const bool isUdpMPEGTS = (scheme == QLatin1String("mpegts"));
    const bool isTcpMPEGTS = (scheme == QLatin1String("tcp"));
    const bool isSrt = (scheme == QLatin1String("srt"));
    const bool isMpegTs = isTcpMPEGTS || isUdpMPEGTS || isSrt;
#ifdef QGC_GST_WHEP
    const bool isWhep = Whep::isWhepUrl(uri);
#else
    const bool isWhep = false;
#endif

    if (!isRtsp && !isUdpH264 && !isUdpH265 && !isMpegTs && !isWhep) {
        qCWarning(GstSourceFactoryLog) << "Unsupported URI scheme:" << scheme << "in" << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    // Owning locals until gst_bin_add*, then nulled (non-owning alias used downstream) so the
    // unconditional gst_clear_object cleanup at the bottom stays safe.
    GstElement* source = nullptr;
    GstElement* parser = nullptr;
    GstElement* rtpDepay = nullptr;
    GstElement* tsdemux = nullptr;
    GstElement* bin = nullptr;
    GstElement* srcbin = nullptr;

    do {
        if (isRtsp) {
            source = buildRtspSource(uri, sourceUrl, config, latencyMs);
#ifdef QGC_GST_WHEP
        } else if (isWhep) {
            source = Whep::createSource(uri, config.audio, (config.webrtcLatencyMs < 0) ? 0u : static_cast<guint>(config.webrtcLatencyMs),
                                        config.jitterBuffer == JitterBuffer::DropOnLatency);
#endif
        } else if (isTcpMPEGTS) {
            source = buildTcpSource(sourceUrl);
        } else if (isSrt) {
            source = buildSrtSource(sourceUrl, (config.srtLatencyMs < 0) ? 0u : static_cast<guint>(config.srtLatencyMs));
        } else {  // isUdpH264 || isUdpH265 || isUdpMPEGTS
            source = buildUdpSource(sourceUrl, isUdpH264, isUdpH265);
        }
        if (!source) {
            break;
        }

        bin = gst_bin_new("sourcebin");
        if (!bin) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_new('sourcebin') failed";
            break;
        }

#ifdef QGC_GST_WHEP
        if (isWhep) {
            if (!gst_bin_add(GST_BIN(bin), source)) {
                qCCritical(GstSourceFactoryLog) << "gst_bin_add(webrtcbin) failed";
                break;
            }
            GstElement* webrtc = source;
            source = nullptr;
            if (linkWhepToVideoChain(bin, webrtc, config)) {
                srcbin = bin;
                bin = nullptr;
            }
            break;
        }
#endif

        parser = gst_element_factory_make(isUdpH265 ? "h265parse" : "parsebin", "parser");
        if (!parser) {
            qCCritical(GstSourceFactoryLog) << "gst_element_factory_make("
                                            << (isUdpH265 ? "'h265parse'" : "'parsebin'") << ") failed";
            break;
        }

        if (isUdpH265) {
            // UDP H.265 has no SDP/RTSP control plane. Make depayloading and parser config explicit
            // so hardware decoders, especially Android MediaCodec, see repeated VPS/SPS/PPS at IDR
            // boundaries instead of depending on parsebin's defaults after startup or reconnect.
            rtpDepay = gst_element_factory_make("rtph265depay", nullptr);
            if (!rtpDepay) {
                qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtph265depay') failed";
                break;
            }
            configureH26xParser(parser);
        } else {
            // parsebin creates the codec parser only after it sees the stream caps. Configure that
            // parser as soon as it is autoplugged, before the pipeline reaches PLAYING.
            (void) g_signal_connect(parser, "deep-element-added", G_CALLBACK(configureAutopluggedParser), nullptr);
        }

        // Older Linux/system GStreamer misnegotiates parser->decoder caps; force avc/hvc1 there only.
        // Bundled 1.28+ SDKs do not need it, and the forced caps break byte-stream HW decoders.
#if defined(QGC_GST_ENABLE_LEGACY_PARSEBIN_CAPS_FILTER)
        if (!isUdpH265) {
            (void) g_signal_connect(parser, "autoplug-query", G_CALLBACK(filterParserCaps), nullptr);
        }
#endif

        // Add individually so ownership is unambiguous on failure: gst_bin_add sinks the ref only
        // on success, so the local stays owning (and gets unref'd by the cleanup block) when it fails.
        if (!gst_bin_add(GST_BIN(bin), source)) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_add(source) failed";
            break;
        }
        GstElement* upstream = source;
        source = nullptr;

        if (rtpDepay && !gst_bin_add(GST_BIN(bin), rtpDepay)) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_add(rtph265depay) failed";
            break;
        }
        GstElement* depay = rtpDepay;
        rtpDepay = nullptr;

        if (!gst_bin_add(GST_BIN(bin), parser)) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_add(parser) failed";
            break;
        }
        GstElement* binParser = parser;
        parser = nullptr;

        // Android can't determine MPEG2-TS via parsebin, so create tsdemux explicitly.
        if (isMpegTs) {
            tsdemux = gst_element_factory_make("tsdemux", nullptr);
            if (!tsdemux) {
                qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('tsdemux') failed";
                break;
            }

            if (!gst_bin_add(GST_BIN(bin), tsdemux)) {
                qCCritical(GstSourceFactoryLog) << "gst_bin_add(tsdemux) failed";
                break;
            }
            GstElement* demux = tsdemux;
            tsdemux = nullptr;

            if (!gst_element_link(upstream, demux)) {
                qCCritical(GstSourceFactoryLog) << "gst_element_link(source, tsdemux) failed";
                break;
            }

            upstream = demux;
        }

        if (isUdpH265) {
            if (!linkUdpRtpToDepayAndParser(bin, upstream, depay, binParser, config, latencyMs)) {
                break;
            }
            if (!addStaticGhostPad(binParser)) {
                break;
            }
        } else {
            if (!linkSourceToParser(bin, upstream, binParser, config, latencyMs, isMpegTs, isRtsp)) {
                break;
            }
        }

        srcbin = bin;
        bin = nullptr;
    } while (0);

    gst_clear_object(&bin);
    gst_clear_object(&parser);
    gst_clear_object(&rtpDepay);
    gst_clear_object(&tsdemux);
    gst_clear_object(&source);

    return srcbin;
}

}  // namespace GStreamer::SourceFactory
