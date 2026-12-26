#include "RcSpeedButtonTest.h"

#include "RcSpeedButton.h"

namespace {

QVariantMap speedButton(bool turnLimited)
{
    const auto speed = [](const QString& name, int percent) {
        return QVariantMap{{QStringLiteral("name"), name}, {QStringLiteral("percent"), percent}};
    };
    return QVariantMap{
        {QStringLiteral("name"), QStringLiteral("Speed")},
        {QStringLiteral("mode"), QStringLiteral("rcSpeed")},
        {QStringLiteral("moveChannel"), 3},
        {QStringLiteral("turnChannel"), 1},
        {QStringLiteral("turnLimited"), turnLimited},
        {QStringLiteral("turnPercent"), 70},
        {QStringLiteral("speeds"),
         QVariantList{speed(QStringLiteral("1"), 30), speed(QStringLiteral("2"), 60), speed(QStringLiteral("3"), 100)}},
    };
}

constexpr RcSpeedButton::Channels kArduRover{1, 2, 3, 4};

}  // namespace

void RcSpeedButtonTest::_chosenSpeedTest()
{
    const QVariantMap button = speedButton(false);
    QHash<QString, int> chosen;
    QCOMPARE(RcSpeedButton::chosenSpeed(0, button, chosen), 0);
    chosen.insert(RcSpeedButton::key(0, button), 2);
    QCOMPARE(RcSpeedButton::chosenSpeed(0, button, chosen), 2);
    // Another button, and a speed the model does not have any more
    QCOMPARE(RcSpeedButton::chosenSpeed(1, button, chosen), 0);
    chosen.insert(RcSpeedButton::key(0, button), 7);
    QCOMPARE(RcSpeedButton::chosenSpeed(0, button, chosen), 2);
}

void RcSpeedButtonTest::_scalesTest()
{
    const QVariantMap other{{QStringLiteral("name"), QStringLiteral("Light")},
                            {QStringLiteral("mode"), QStringLiteral("toggle")}};
    QHash<QString, int> chosen;

    // Movement and turning alike
    QVariantList buttons{other, speedButton(false)};
    RcSpeedButton::Scales scales = RcSpeedButton::scales(buttons, chosen, kArduRover);
    QCOMPARE(scales.throttle, 0.3);
    QCOMPARE(scales.roll, 0.3);
    QCOMPARE(scales.pitch, 1.0);
    QCOMPARE(scales.yaw, 1.0);

    // With a limit the turn has that share of every speed
    buttons[1] = speedButton(true);
    for (const auto& [speed, share] : {std::pair(0, 0.3), std::pair(1, 0.6), std::pair(2, 1.0)}) {
        chosen.insert(RcSpeedButton::key(1, buttons.at(1).toMap()), speed);
        scales = RcSpeedButton::scales(buttons, chosen, kArduRover);
        QCOMPARE(scales.throttle, share);
        QCOMPARE(scales.roll, share * 0.7);
    }
    QVERIFY(scales.undriven.isEmpty());

    // A model without such a button limits nothing
    scales = RcSpeedButton::scales(QVariantList{other}, chosen, kArduRover);
    QCOMPARE(scales.throttle, 1.0);
    QCOMPARE(scales.roll, 1.0);
}

void RcSpeedButtonTest::_channelsTest()
{
    const QVariantList buttons{speedButton(true)};
    // Channels not known yet: the move channel is the throttle's, the turn channel the steering's
    RcSpeedButton::Scales scales = RcSpeedButton::scales(buttons, {}, RcSpeedButton::Channels());
    QCOMPARE(scales.throttle, 0.3);
    QCOMPARE(scales.roll, 0.3 * 0.7);
    QVERIFY(scales.undriven.isEmpty());

    // Another order of the channels: the limit goes to the stick that drives the channel
    scales = RcSpeedButton::scales(buttons, {}, RcSpeedButton::Channels{3, 4, 2, 1});
    QCOMPARE(scales.roll, 0.3);
    QCOMPARE(scales.yaw, 0.3 * 0.7);
    QCOMPARE(scales.throttle, 1.0);

    // Channels no stick drives are told, not limited
    scales = RcSpeedButton::scales(buttons, {}, RcSpeedButton::Channels{5, 6, 7, 8});
    QCOMPARE(scales.undriven, (QList<int>{3, 1}));
    QCOMPARE(scales.throttle, 1.0);
}

UT_REGISTER_TEST_LIGHTWEIGHT(RcSpeedButtonTest, TestLabel::Unit)
