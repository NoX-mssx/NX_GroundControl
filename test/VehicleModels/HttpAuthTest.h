#pragma once

#include "UnitTest.h"

/// HTTP logins to cameras: Digest (MD5, SHA-256) and Basic answered for each fresh challenge
class HttpAuthTest : public UnitTest
{
    Q_OBJECT

private slots:
    void _rfcExampleTest();
    void _dahuaChallengeTest();
    void _utf8PasswordTest();
    void _sessionAndNoQopTest();
    void _schemeChoiceTest();
    void _challengeSplitTest();
};
