#include "RcSpeedButton.h"

#include <algorithm>

namespace {

double share(const QVariant& percent)
{
    return std::clamp(percent.toDouble(), 1.0, 100.0) / 100.0;
}

}  // namespace

namespace RcSpeedButton {

bool isRcSpeed(const QVariantMap& button)
{
    return button.value(QStringLiteral("mode")).toString() == QLatin1String(kMode);
}

int speedCount(const QVariantMap& button)
{
    return static_cast<int>(button.value(QStringLiteral("speeds")).toList().count());
}

QString key(int buttonIndex, const QVariantMap& button)
{
    return QStringLiteral("%1 %2").arg(buttonIndex).arg(button.value(QStringLiteral("name")).toString());
}

int chosenSpeed(int buttonIndex, const QVariantMap& button, const QHash<QString, int>& chosen)
{
    return std::clamp(chosen.value(key(buttonIndex, button), 0), 0, std::max(0, speedCount(button) - 1));
}

Scales scales(const QVariantList& buttons, const QHash<QString, int>& chosen, const Channels& channels)
{
    Scales result;
    const bool known = channels.throttle > 0;

    const auto limit = [&result, &channels, known](int channel, double factor, double& otherwise) {
        if (!known) {
            otherwise *= factor;
        } else if (channel == channels.throttle) {
            result.throttle *= factor;
        } else if (channel == channels.roll) {
            result.roll *= factor;
        } else if (channel == channels.yaw) {
            result.yaw *= factor;
        } else if (channel == channels.pitch) {
            result.pitch *= factor;
        } else if (!result.undriven.contains(channel)) {
            result.undriven.append(channel);
        }
    };

    for (int i = 0; i < buttons.count(); i++) {
        const QVariantMap button = buttons.at(i).toMap();
        const QVariantList speeds = button.value(QStringLiteral("speeds")).toList();
        if (!isRcSpeed(button) || speeds.isEmpty()) {
            continue;
        }
        const QVariantMap speed = speeds.at(chosenSpeed(i, button, chosen)).toMap();
        const double move = share(speed.value(QStringLiteral("percent"), 100));
        const double turn = button.value(QStringLiteral("turnLimited")).toBool()
                                ? (move * share(button.value(QStringLiteral("turnPercent"), 100)))
                                : move;
        limit(button.value(QStringLiteral("moveChannel")).toInt(), move, result.throttle);
        limit(button.value(QStringLiteral("turnChannel")).toInt(), turn, result.roll);
    }
    return result;
}

}  // namespace RcSpeedButton
