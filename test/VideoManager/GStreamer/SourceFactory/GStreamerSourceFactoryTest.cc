#include "GStreamerTest.h"

#ifdef QGC_GST_STREAMING

#include <QtCore/QRegularExpression>
#include <QtCore/QScopeGuard>
#include <gst/gst.h>

#include "GstSourceFactory.h"
#ifdef QGC_GST_WHEP
#include "GstWhepSource.h"
#endif
#include "WebRtcTrust.h"

namespace {

// Borrowed (bin-owned) first child whose element-factory name matches, or nullptr.
GstElement* findChildByFactoryName(GstElement* bin, const char* factoryName)
{
    GstIterator* it = gst_bin_iterate_elements(GST_BIN(bin));
    GValue item = G_VALUE_INIT;
    GstElement* match = nullptr;
    bool done = false;
    while (!done) {
        switch (gst_iterator_next(it, &item)) {
            case GST_ITERATOR_OK: {
                GstElement* child = GST_ELEMENT(g_value_get_object(&item));
                GstElementFactory* f = gst_element_get_factory(child);
                if (f && (g_strcmp0(GST_OBJECT_NAME(f), factoryName) == 0)) {
                    match = child;
                    done = true;
                }
                g_value_reset(&item);
                break;
            }
            case GST_ITERATOR_RESYNC:
                gst_iterator_resync(it);
                break;
            default:
                done = true;
                break;
        }
    }
    g_value_unset(&item);
    gst_iterator_free(it);
    return match;
}

}  // namespace

void GStreamerTest::_testSourceFactoryUdpRtpJitterBuffer()
{
    if (!gst_element_factory_find("udpsrc") || !gst_element_factory_find("rtpjitterbuffer")) {
        QSKIP("udpsrc/rtpjitterbuffer plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    config.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::DropOnLatency;
    config.latencyMs = 80;
    config.doRetransmission = true;

    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("udp://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* jb = findChildByFactoryName(bin, "rtpjitterbuffer");
    QVERIFY2(jb, "static UDP-RTP path must insert an rtpjitterbuffer at NULL state");

    guint latency = 0;
    gboolean doLost = FALSE, doRtx = FALSE, dropOnLatency = FALSE;
    gint rtxDelay = 0, rtxMaxRetries = 0;
    g_object_get(jb, "latency", &latency, "do-lost", &doLost, "do-retransmission", &doRtx, "drop-on-latency",
                 &dropOnLatency, "rtx-delay", &rtxDelay, "rtx-max-retries", &rtxMaxRetries, nullptr);
    QCOMPARE(latency, 80u);
    QCOMPARE(doLost, TRUE);
    QCOMPARE(doRtx, TRUE);
    QCOMPARE(dropOnLatency, TRUE);
    QCOMPARE(rtxDelay, 25);
    QCOMPARE(rtxMaxRetries, 1);
}

void GStreamerTest::_testSourceFactoryJitterBufferNone()
{
    if (!gst_element_factory_find("udpsrc")) {
        QSKIP("udpsrc plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    config.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::None;

    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("udp://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    QVERIFY2(!findChildByFactoryName(bin, "rtpjitterbuffer"),
             "JitterBuffer::None must link the source straight to the parser");
}

void GStreamerTest::_testSourceFactoryNoRetransmission()
{
    if (!gst_element_factory_find("udpsrc") || !gst_element_factory_find("rtpjitterbuffer")) {
        QSKIP("udpsrc/rtpjitterbuffer plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    config.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::Buffered;
    config.doRetransmission = false;

    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("udp://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* jb = findChildByFactoryName(bin, "rtpjitterbuffer");
    QVERIFY(jb);

    gboolean doRtx = TRUE, dropOnLatency = TRUE;
    g_object_get(jb, "do-retransmission", &doRtx, "drop-on-latency", &dropOnLatency, nullptr);
    QCOMPARE(doRtx, FALSE);
    QCOMPARE(dropOnLatency, FALSE);
}

void GStreamerTest::_testSourceFactoryRtspExcludesStaticJitterBuffer()
{
    if (!gst_element_factory_find("rtspsrc")) {
        QSKIP("rtspsrc plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    config.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::DropOnLatency;

    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("rtsp://127.0.0.1:8554/test"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    QVERIFY2(!findChildByFactoryName(bin, "rtpjitterbuffer"),
             "rtspsrc owns its internal jitterbuffer; the factory must not add a second one");
}

void GStreamerTest::_testSourceFactoryRtspKeepsLive()
{
    GstElementFactory* factory = gst_element_factory_find("rtspsrc");
    if (!factory) {
        QSKIP("rtspsrc plugin unavailable");
    }
    gst_object_unref(factory);

    // A buffered jitter buffer, as outside low latency mode, and frames shown as they come: the cap on its length holds
    GStreamer::SourceFactory::Config config;
    config.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::Buffered;
    config.latencyMs = 200;

    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("rtsp://127.0.0.1:8554/test"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* rtspsrc = findChildByFactoryName(bin, "rtspsrc");
    QVERIFY(rtspsrc);
    guint latency = 0;
    gboolean dropOnLatency = FALSE;
    g_object_get(rtspsrc, "latency", &latency, "drop-on-latency", &dropOnLatency, nullptr);
    QCOMPARE(latency, 200u);
    QVERIFY2(dropOnLatency, "the jitter buffer must not grow past its latency when the picture falls behind");

    GParamSpec* const protocolsSpec = g_object_class_find_property(G_OBJECT_GET_CLASS(rtspsrc), "protocols");
    QVERIFY(protocolsSpec);
    GValue protocols = G_VALUE_INIT;
    g_value_init(&protocols, G_PARAM_SPEC_VALUE_TYPE(protocolsSpec));
    g_object_get_property(G_OBJECT(rtspsrc), "protocols", &protocols);
    const guint actual = g_value_get_flags(&protocols);
    g_value_unset(&protocols);
    auto* const flags = static_cast<GFlagsClass*>(g_type_class_ref(G_PARAM_SPEC_VALUE_TYPE(protocolsSpec)));
    const GFlagsValue* const tcp = g_flags_get_value_by_nick(flags, "tcp");
    const guint expected = tcp ? tcp->value : 0u;
    g_type_class_unref(flags);
    QVERIFY(expected != 0u);
    QCOMPARE(actual, expected);

    // Frames lined up by time stamps: no cap, or a camera clock that runs fast would lose most frames
    config.rtspDropOnLatency = false;
    GstElement* syncedBin = GStreamer::SourceFactory::create(QStringLiteral("rtsp://127.0.0.1:8554/test"), config);
    QVERIFY(syncedBin);
    const auto syncedCleanup = qScopeGuard([&] { gst_object_unref(syncedBin); });
    GstElement* syncedRtspsrc = findChildByFactoryName(syncedBin, "rtspsrc");
    QVERIFY(syncedRtspsrc);
    g_object_get(syncedRtspsrc, "drop-on-latency", &dropOnLatency, nullptr);
    QCOMPARE(dropOnLatency, FALSE);
}

void GStreamerTest::_testSourceFactoryRejectsBadUri()
{
    ignoreLogMessage("Video.GStreamer.GstSourceFactory", QtCriticalMsg,
                     QRegularExpression(QStringLiteral("URI is not specified|Invalid UDP port")));
    ignoreLogMessage("Video.GStreamer.GstSourceFactory", QtWarningMsg,
                     QRegularExpression(QStringLiteral("Unsupported URI scheme")));

    GStreamer::SourceFactory::Config config;
    QVERIFY(!GStreamer::SourceFactory::create(QString(), config));
    QVERIFY(!GStreamer::SourceFactory::create(QStringLiteral("ftp://127.0.0.1/x"), config));
    QVERIFY(!GStreamer::SourceFactory::create(QStringLiteral("udp://127.0.0.1:0"), config));
    QVERIFY(!GStreamer::SourceFactory::create(QStringLiteral("udp://127.0.0.1:99999"), config));
}

void GStreamerTest::_testSourceFactoryTcpMpegTs()
{
    if (!gst_element_factory_find("tcpclientsrc") || !gst_element_factory_find("tsdemux")) {
        QSKIP("tcpclientsrc/tsdemux plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("tcp://192.168.1.50:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* src = findChildByFactoryName(bin, "tcpclientsrc");
    QVERIFY2(src, "tcp:// must build a tcpclientsrc");
    gchar* host = nullptr;
    gint port = 0;
    g_object_get(src, "host", &host, "port", &port, nullptr);
    const auto hostCleanup = qScopeGuard([&] { g_free(host); });
    QCOMPARE(QString::fromUtf8(host), QStringLiteral("192.168.1.50"));
    QCOMPARE(port, 5600);

    QVERIFY2(findChildByFactoryName(bin, "tsdemux"), "MPEG-TS over TCP must insert tsdemux explicitly");
    QVERIFY2(!findChildByFactoryName(bin, "rtpjitterbuffer"), "raw MPEG-TS is not RTP; no jitterbuffer");
}

void GStreamerTest::_testSourceFactoryRejectsBadTcpUri()
{
    ignoreLogMessage("Video.GStreamer.GstSourceFactory", QtCriticalMsg,
                     QRegularExpression(QStringLiteral("Invalid TCP port|Missing host in TCP URI")));

    GStreamer::SourceFactory::Config config;
    QVERIFY2(!GStreamer::SourceFactory::create(QStringLiteral("tcp://192.168.1.50"), config),
             "tcp:// without a port must be rejected");
    QVERIFY2(!GStreamer::SourceFactory::create(QStringLiteral("tcp://:5600"), config),
             "tcp:// without a host must be rejected");
    QVERIFY2(!GStreamer::SourceFactory::create(QStringLiteral("tcp://192.168.1.50:0"), config),
             "tcp:// with port 0 must be rejected");
}

void GStreamerTest::_testSourceFactoryUdp265Caps()
{
    if (!gst_element_factory_find("udpsrc") || !gst_element_factory_find("rtpjitterbuffer")) {
        QSKIP("udpsrc/rtpjitterbuffer plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("udp265://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* src = findChildByFactoryName(bin, "udpsrc");
    QVERIFY2(src, "udp265:// must build a udpsrc");

    GstCaps* caps = nullptr;
    g_object_get(src, "caps", &caps, nullptr);
    QVERIFY2(caps, "udp265:// must set H265 RTP caps on udpsrc");
    const GstStructure* st = gst_caps_get_structure(caps, 0);
    const gchar* encName = gst_structure_get_string(st, "encoding-name");
    QCOMPARE(QString::fromUtf8(encName), QStringLiteral("H265"));
    gst_caps_unref(caps);

    QVERIFY2(findChildByFactoryName(bin, "rtpjitterbuffer"), "udp265 RTP path must insert a jitterbuffer");
    QVERIFY2(!findChildByFactoryName(bin, "tsdemux"), "udp265 is RTP, not MPEG-TS; no tsdemux");
}

void GStreamerTest::_testSourceFactoryUdp265UsesExplicitDepayAndParser()
{
    if (!gst_element_factory_find("udpsrc") || !gst_element_factory_find("rtph265depay") ||
        !gst_element_factory_find("h265parse")) {
        QSKIP("udp265 RTP/H265 plugins unavailable");
    }

    GStreamer::SourceFactory::Config config;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("udp265://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    QVERIFY2(findChildByFactoryName(bin, "rtph265depay"), "udp265:// must depayload H265 RTP explicitly");

    GstElement* parser = findChildByFactoryName(bin, "h265parse");
    QVERIFY2(parser, "udp265:// must parse H265 explicitly");

    gint configInterval = 0;
    g_object_get(parser, "config-interval", &configInterval, nullptr);
    QCOMPARE(configInterval, -1);
}

void GStreamerTest::_testSourceFactoryUdpH264Caps()
{
    if (!gst_element_factory_find("udpsrc")) {
        QSKIP("udpsrc plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("udp://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* src = findChildByFactoryName(bin, "udpsrc");
    QVERIFY(src);

    GstCaps* caps = nullptr;
    g_object_get(src, "caps", &caps, nullptr);
    QVERIFY2(caps, "udp:// must set H264 RTP caps");
    const GstStructure* st = gst_caps_get_structure(caps, 0);
    const gchar* media = gst_structure_get_string(st, "media");
    const gchar* encName = gst_structure_get_string(st, "encoding-name");
    QCOMPARE(QString::fromUtf8(media), QStringLiteral("video"));
    QCOMPARE(QString::fromUtf8(encName), QStringLiteral("H264"));
    gst_caps_unref(caps);
}

void GStreamerTest::_testSourceFactoryUdpMpegTs()
{
    if (!gst_element_factory_find("udpsrc") || !gst_element_factory_find("tsdemux")) {
        QSKIP("udpsrc/tsdemux plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("mpegts://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* src = findChildByFactoryName(bin, "udpsrc");
    QVERIFY2(src, "mpegts:// must build a udpsrc");

    GstCaps* caps = nullptr;
    g_object_get(src, "caps", &caps, nullptr);
    if (caps) {
        gst_caps_unref(caps);
    }
    QVERIFY2(!caps, "raw MPEG-TS over UDP must not force RTP caps on udpsrc");

    QVERIFY2(findChildByFactoryName(bin, "tsdemux"), "mpegts:// must insert tsdemux");
    QVERIFY2(!findChildByFactoryName(bin, "rtpjitterbuffer"), "raw MPEG-TS is not RTP; no jitterbuffer");
}

void GStreamerTest::_testSourceFactorySchemeCaseInsensitive()
{
    if (!gst_element_factory_find("udpsrc")) {
        QSKIP("udpsrc plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("UDP://127.0.0.1:5600"), config);
    QVERIFY2(bin, "uppercase scheme must be accepted (scheme is lower-cased before matching)");
    gst_object_unref(bin);
}

void GStreamerTest::_testSourceFactoryNegativeLatencyClamped()
{
    if (!gst_element_factory_find("udpsrc") || !gst_element_factory_find("rtpjitterbuffer")) {
        QSKIP("udpsrc/rtpjitterbuffer plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    config.latencyMs = -100;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("udp://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* jb = findChildByFactoryName(bin, "rtpjitterbuffer");
    QVERIFY(jb);
    guint latency = 99999;
    g_object_get(jb, "latency", &latency, nullptr);
    QCOMPARE(latency, 0u);
}

void GStreamerTest::_testSourceFactoryDynamicRtpLinkFailureCleansJitterBuffer()
{
    if (!gst_element_factory_find("udpsrc") || !gst_element_factory_find("tsdemux") ||
        !gst_element_factory_find("rtpjitterbuffer")) {
        QSKIP("udpsrc/tsdemux/rtpjitterbuffer plugin unavailable");
    }

    GStreamer::SourceFactory::Config config;
    config.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::DropOnLatency;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("mpegts://127.0.0.1:5600"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* tsdemux = findChildByFactoryName(bin, "tsdemux");
    QVERIFY(tsdemux);
    GstElement* parser = findChildByFactoryName(bin, "parsebin");
    QVERIFY(parser);

    GstPad* parserSink = gst_element_get_static_pad(parser, "sink");
    QVERIFY(parserSink);
    const auto parserSinkCleanup = qScopeGuard([&] { gst_object_unref(parserSink); });
    QVERIFY(!gst_pad_is_linked(parserSink));

    static GstStaticPadTemplate sRtpPadTemplate = GST_STATIC_PAD_TEMPLATE(
        "stray_rtp", GST_PAD_SRC, GST_PAD_SOMETIMES,
        GST_STATIC_CAPS("application/x-rtp, media=(string)video, clock-rate=(int)90000, encoding-name=(string)H264"));

    GstPad* strayPad = gst_pad_new_from_static_template(&sRtpPadTemplate, "stray_rtp");
    QVERIFY(strayPad);
    const auto padCleanup = qScopeGuard([&] { gst_object_unref(strayPad); });

    ignoreLogMessage("Video.GStreamer.GstSourceFactory", QtWarningMsg,
                     QRegularExpression(QStringLiteral("gst_element_link_pads\\(\\) failed")));
    g_signal_emit_by_name(tsdemux, "pad-added", strayPad);

    QVERIFY2(!gst_pad_is_linked(parserSink),
             "a failed dynamic RTP pad link must leave parsebin available for the next valid pad");
    QVERIFY2(!findChildByFactoryName(bin, "rtpjitterbuffer"),
             "a failed dynamic RTP pad link must remove its temporary jitterbuffer");
}

void GStreamerTest::_testWhepUrls()
{
#ifdef QGC_GST_WHEP
    using namespace GStreamer::Whep;
    QVERIFY(isWhepUrl(QStringLiteral("http://10.0.0.1:8889/front-sd/whep")));
    QVERIFY(isWhepUrl(QStringLiteral("HTTPS://server/cam/whep")));
    QVERIFY(isWhepUrl(QStringLiteral("whep://server:8889/cam")));
    QVERIFY(!isWhepUrl(QStringLiteral("rtsp://10.0.0.1:8554/cam")));
    QVERIFY(!isWhepUrl(QStringLiteral("srt://10.0.0.1:8890?streamid=read:cam")));

    // The MediaMTX page address takes its WHEP endpoint; user and password stay out of it
    QCOMPARE(endpointUrl(QStringLiteral("http://user:pass@10.0.0.1:8889/front-sub/")).toString(),
             QStringLiteral("http://10.0.0.1:8889/front-sub/whep"));
    QCOMPARE(endpointUrl(QStringLiteral("http://10.0.0.1:8889/front-sub/whep")).toString(),
             QStringLiteral("http://10.0.0.1:8889/front-sub/whep"));
    QCOMPARE(endpointUrl(QStringLiteral("wheps://server/cam")).toString(), QStringLiteral("https://server/cam/whep"));

    QCOMPARE(streamName(QStringLiteral("http://10.0.0.1:8889/front-sd/whep")), QStringLiteral("front-sd"));
    QCOMPARE(streamName(QStringLiteral("http://10.0.0.1:8889/")), QStringLiteral("10.0.0.1"));
#else
    QSKIP("built without WebRTC (WHEP)");
#endif
}

void GStreamerTest::_testWebRtcTrust()
{
    // No stream is trusted unless it is on the list
    WebRtcTrust::setAddresses({});
    QVERIFY(!WebRtcTrust::trusts(QStringLiteral("https://10.0.0.1:8889/cam1_main/whep")));

    WebRtcTrust::setAddresses({QStringLiteral("https://user:pass@10.0.0.1:8889/cam1_main"),
                               QStringLiteral("https://10.0.0.1:8889/cam1_sub/whep"),
                               QStringLiteral("rtsp://10.0.0.1:8554/cam3"), QString()});
    // Any form of the address of the same stream
    QVERIFY(WebRtcTrust::trusts(QStringLiteral("https://10.0.0.1:8889/cam1_main/whep")));
    QVERIFY(WebRtcTrust::trusts(QStringLiteral("wheps://10.0.0.1:8889/cam1_main/")));
    QVERIFY(WebRtcTrust::trusts(QStringLiteral("https://10.0.0.1:8889/cam1_sub")));
    // Not another stream, port or server
    QVERIFY(!WebRtcTrust::trusts(QStringLiteral("https://10.0.0.1:8889/cam2_main/whep")));
    QVERIFY(!WebRtcTrust::trusts(QStringLiteral("https://10.0.0.1/cam1_main/whep")));
    QVERIFY(!WebRtcTrust::trusts(QStringLiteral("https://10.0.0.2:8889/cam1_main/whep")));
    QVERIFY(!WebRtcTrust::trusts(QString()));

    WebRtcTrust::setAddresses({});
    QVERIFY(!WebRtcTrust::trusts(QStringLiteral("https://10.0.0.1:8889/cam1_main/whep")));
}

void GStreamerTest::_testWhepAnswerCandidates()
{
#ifdef QGC_GST_WHEP
    using namespace GStreamer::Whep;
    // MediaMTX lists every interface of its machine; only the one the request went to is kept
    const QByteArray answer = QByteArrayLiteral(
        "v=0\r\n"
        "o=- 1 1 IN IP4 127.0.0.1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "a=candidate:1 1 udp 2130706431 10.90.0.1 8189 typ host\r\n"
        "a=candidate:2 1 udp 2130706431 10.20.7.1 8189 typ host\r\n"
        "a=candidate:3 1 udp 2130706431 10.20.8.1 8189 typ host\r\n"
        "a=candidate:4 1 udp 2130706431 2001:db8::7 8189 typ host\r\n"
        "a=candidate:5 1 udp 1694498815 198.51.100.7 8189 typ srflx raddr 0.0.0.0 rport 8189\r\n"
        "a=end-of-candidates\r\n");

    const AnswerCandidates kept = keepCandidatesOn(answer, QStringLiteral("10.20.7.1"));
    QCOMPARE(kept.total, 5);
    QCOMPARE(kept.onHost, 1);
    QVERIFY(kept.sdp.contains("a=candidate:2 1 udp 2130706431 10.20.7.1 8189 typ host\r\n"));
    QVERIFY(!kept.sdp.contains("10.90.0.1"));
    QVERIFY(!kept.sdp.contains("10.20.8.1"));
    QVERIFY(!kept.sdp.contains("2001:db8::7"));
    QVERIFY(!kept.sdp.contains("198.51.100.7"));
    // Everything else stays, with its line ends
    QVERIFY(kept.sdp.startsWith("v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"));
    QVERIFY(kept.sdp.endsWith("a=end-of-candidates\r\n"));

    // No candidate on the host, or a host name: the answer goes as it came
    const AnswerCandidates none = keepCandidatesOn(answer, QStringLiteral("10.20.9.1"));
    QCOMPARE(none.total, 5);
    QCOMPARE(none.onHost, 0);
    QCOMPARE(none.sdp, answer);
    QCOMPARE(keepCandidatesOn(answer, QStringLiteral("vps.example")).sdp, answer);

    // IPv6 host, written another way
    QCOMPARE(keepCandidatesOn(answer, QStringLiteral("2001:0db8:0:0:0:0:0:7")).onHost, 1);
#else
    QSKIP("built without WebRTC (WHEP)");
#endif
}

void GStreamerTest::_testSourceFactoryWhepUsesWebrtcbin()
{
#ifdef QGC_GST_WHEP
    for (const char* name : {"webrtcbin", "rtph264depay", "h264parse"}) {
        GstElementFactory* factory = gst_element_factory_find(name);
        if (!factory) {
            QSKIP(qPrintable(QStringLiteral("%1 plugin unavailable").arg(QString::fromUtf8(name))));
        }
        gst_object_unref(factory);
    }

    GStreamer::SourceFactory::Config config;
    config.jitterBuffer = GStreamer::SourceFactory::JitterBuffer::Buffered;
    config.webrtcLatencyMs = 120;
    GstElement* bin = GStreamer::SourceFactory::create(QStringLiteral("http://127.0.0.1:8889/cam/whep"), config);
    QVERIFY(bin);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(bin); });

    GstElement* webrtc = findChildByFactoryName(bin, "webrtcbin");
    QVERIFY(webrtc);
    QCOMPARE(QString::fromUtf8(GST_OBJECT_NAME(webrtc)), QStringLiteral("source"));
    guint latency = 0;
    g_object_get(webrtc, "latency", &latency, nullptr);
    QCOMPARE(latency, 120u);
    QVERIFY2(!findChildByFactoryName(bin, "rtpjitterbuffer"), "webrtcbin buffers RTP itself; none may be added in front of the parser");

    // A fixed video chain instead of parsebin: rtph264depay → h264parse (SPS/PPS at every IDR) → byte-stream/au,
    // with the bin's output pad there before any media arrives
    QVERIFY(!findChildByFactoryName(bin, "parsebin"));
    QVERIFY(findChildByFactoryName(bin, "rtph264depay"));
    GstElement* parser = findChildByFactoryName(bin, "h264parse");
    QVERIFY(parser);
    gint configInterval = 0;
    g_object_get(parser, "config-interval", &configInterval, nullptr);
    QCOMPARE(configInterval, -1);
    GstElement* filter = findChildByFactoryName(bin, "capsfilter");
    QVERIFY(filter);
    GstCaps* caps = nullptr;
    g_object_get(filter, "caps", &caps, nullptr);
    QVERIFY(caps);
    GstCaps* expected = gst_caps_from_string("video/x-h264,stream-format=byte-stream,alignment=au");
    const bool equal = gst_caps_is_equal(caps, expected);
    gst_caps_unref(expected);
    gst_caps_unref(caps);
    QVERIFY2(equal, "only the H.264 format is fixed: no profile, level or frame size");
    GstPad* src = gst_element_get_static_pad(bin, "src");
    QVERIFY2(src, "the source bin's output pad is there from the start");
    gst_object_unref(src);
#else
    QSKIP("built without WebRTC (WHEP)");
#endif
}

#endif
