#pragma once

#include "UnitTest.h"

/// The camera speaker track chosen from an RTSP DESCRIBE answer for the microphone (ONVIF backchannel)
class RtspTalkSdpTest : public UnitTest
{
    Q_OBJECT

private slots:
    void _noBackchannelTest();
    void _g711AfterAacTest();
    void _payloadsInOneMediaTest();
    void _onlyAacTest();
    void _otherRateTest();
};
