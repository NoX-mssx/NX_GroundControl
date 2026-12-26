#include "MotorTelemetryMonitorTest.h"

#include "MotorTelemetryMonitor.h"

void MotorTelemetryMonitorTest::_shareOfStrokeTest()
{
    const auto share = [](int pwm) { return MotorTelemetryMonitor::shareOfStroke(pwm, 988, 1500, 2010, 20); };
    // At rest, and within the dead zone
    QCOMPARE(share(1500), 0.0);
    QCOMPARE(share(1520), 0.0);
    QCOMPARE(share(1480), 0.0);
    // Either way, whose strokes need not be equal
    QCOMPARE(share(2010), 1.0);
    QCOMPARE(share(988), 1.0);
    QCOMPARE(share(1765), 0.5);
    QCOMPARE(share(1234), 0.5);
    // Past the ends
    QCOMPARE(share(2100), 1.0);
    QCOMPARE(share(900), 1.0);
    // A channel without a stroke
    QCOMPARE(MotorTelemetryMonitor::shareOfStroke(1600, 1500, 1500, 1500, 30), 0.0);
}

UT_REGISTER_TEST_LIGHTWEIGHT(MotorTelemetryMonitorTest, TestLabel::Unit)
