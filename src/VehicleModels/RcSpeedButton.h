#pragma once

#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QString>
#include <QtCore/QVariantList>
#include <QtCore/QVariantMap>

/// NX: the "speed by RC channel" button of a vehicle model: a segment per speed on the main screen, each a share of the
/// full stroke of the channel the vehicle drives forward and backward on. It works on the sticks as they are sent, so
/// the vehicle needs no speeds of its own.
///
///     { name, mode: "rcSpeed", moveChannel, turnChannel, turnLimited, turnPercent, speeds: [{ name, percent }] }
///
/// The turn channel keeps its full stroke at every speed, or turnPercent of it with turnLimited. One of the speeds is
/// always chosen: the first one until the operator picks another.
namespace RcSpeedButton {

inline constexpr const char* kMode = "rcSpeed";

/// The channels the four sticks drive (ArduPilot's RCMAP_x); 0 while not known
struct Channels
{
    int roll = 0;
    int pitch = 0;
    int throttle = 0;
    int yaw = 0;
};

/// What the sticks are multiplied by, 0 to 1
struct Scales
{
    double roll = 1.0;
    double pitch = 1.0;
    double throttle = 1.0;
    double yaw = 1.0;
    QList<int> undriven;  ///< Channels of the buttons that no stick drives: nothing is limited there
};

bool isRcSpeed(const QVariantMap& button);
int speedCount(const QVariantMap& button);
/// Under what the chosen speed of a button is remembered (LinkConfiguration::rcSpeeds)
QString key(int buttonIndex, const QVariantMap& button);
/// The speed chosen on a button, from 0
int chosenSpeed(int buttonIndex, const QVariantMap& button, const QHash<QString, int>& chosen);
/// All such buttons of a model together. While @p channels are not known, a button is taken at its word: its move
/// channel is the throttle's and its turn channel the steering's (roll).
Scales scales(const QVariantList& buttons, const QHash<QString, int>& chosen, const Channels& channels);

}  // namespace RcSpeedButton
