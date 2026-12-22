#include "RtspTalkSdpTest.h"

#include <QtTest/QTest>

#include "RtspTalkClient.h"

namespace {

// The answer of a Dahua camera without the backchannel (ONVIF off, or no proto=Onvif)
const QByteArray kVideoAndSound =
    "v=0\r\no=- 2229913047 2229913047 IN IP4 0.0.0.0\r\ns=Media Server\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\n"
    "a=control:*\r\na=range:npt=now-\r\n"
    "m=video 0 RTP/AVP 96\r\na=control:trackID=0\r\na=rtpmap:96 H264/90000\r\na=recvonly\r\n"
    "m=audio 0 RTP/AVP 8\r\na=control:trackID=1\r\na=rtpmap:8 PCMA/8000\r\na=recvonly\r\n";

}  // namespace

void RtspTalkSdpTest::_noBackchannelTest()
{
    const RtspTalkClient::Backchannel backchannel = RtspTalkClient::chooseBackchannel(kVideoAndSound);
    QVERIFY(!backchannel.offered);
    QCOMPARE(backchannel.payloadType, -1);
    QVERIFY(backchannel.video);
    QVERIFY(backchannel.cameraSound);
}

void RtspTalkSdpTest::_g711AfterAacTest()
{
    // Dahua with proto=Onvif offers several speaker tracks, AAC first
    const QByteArray sdp = kVideoAndSound +
        "m=audio 0 RTP/AVP 97\r\na=control:trackID=5\r\na=rtpmap:97 MPEG4-GENERIC/16000\r\na=sendonly\r\n"
        "m=audio 0 RTP/AVP 0\r\na=control:trackID=6\r\na=rtpmap:0 PCMU/8000\r\na=sendonly\r\n"
        "m=audio 0 RTP/AVP 8\r\na=control:trackID=7\r\na=rtpmap:8 PCMA/8000\r\na=sendonly\r\n";
    const RtspTalkClient::Backchannel backchannel = RtspTalkClient::chooseBackchannel(sdp);
    QVERIFY(backchannel.offered);
    QCOMPARE(backchannel.payloadType, 0);
    QVERIFY(backchannel.ulaw);
    QCOMPARE(backchannel.control, QStringLiteral("trackID=6"));
    QCOMPARE(backchannel.otherFormats, QStringList{QStringLiteral("MPEG4-GENERIC/16000")});
}

void RtspTalkSdpTest::_payloadsInOneMediaTest()
{
    // One speaker track with several payloads; a dynamic number of another media does not mix in
    const QByteArray sdp = kVideoAndSound +
        "m=audio 0 RTP/AVP 96 8\r\na=control:trackID=4\r\na=rtpmap:96 MPEG4-GENERIC/8000\r\na=rtpmap:8 PCMA/8000\r\na=sendonly\r\n";
    const RtspTalkClient::Backchannel backchannel = RtspTalkClient::chooseBackchannel(sdp);
    QCOMPARE(backchannel.payloadType, 8);
    QVERIFY(!backchannel.ulaw);
    QCOMPARE(backchannel.control, QStringLiteral("trackID=4"));
}

void RtspTalkSdpTest::_onlyAacTest()
{
    const QByteArray sdp = kVideoAndSound +
        "m=audio 0 RTP/AVP 97\r\na=control:trackID=5\r\na=rtpmap:97 MPEG4-GENERIC/16000\r\na=sendonly\r\n";
    const RtspTalkClient::Backchannel backchannel = RtspTalkClient::chooseBackchannel(sdp);
    QVERIFY(backchannel.offered);
    QCOMPARE(backchannel.payloadType, -1);
    QCOMPARE(backchannel.otherFormats, QStringList{QStringLiteral("MPEG4-GENERIC/16000")});
}

void RtspTalkSdpTest::_otherRateTest()
{
    // G.711 at 16 kHz is not taken: the audio sent is 8 kHz
    const QByteArray sdp = kVideoAndSound +
        "m=audio 0 RTP/AVP 98\r\na=control:trackID=5\r\na=rtpmap:98 PCMA/16000\r\na=sendonly\r\n"
        "m=audio 0 RTP/AVP 8\r\na=control:trackID=6\r\na=sendonly\r\n";
    const RtspTalkClient::Backchannel backchannel = RtspTalkClient::chooseBackchannel(sdp);
    QCOMPARE(backchannel.payloadType, 8);
    QCOMPARE(backchannel.control, QStringLiteral("trackID=6"));
    QCOMPARE(backchannel.otherFormats, QStringList{QStringLiteral("PCMA/16000")});
}

UT_REGISTER_TEST_LIGHTWEIGHT(RtspTalkSdpTest, TestLabel::Unit)
