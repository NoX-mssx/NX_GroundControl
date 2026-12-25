#pragma once

#include <cmath>

/// NX: driving a vehicle rear end first ("Reverse" in the gear menu of the fly view): forward on the stick drives it
/// backward, and right turns right as seen in the rear camera.
///
/// Turning right is clockwise whichever end leads, so only the throttle changes its sign. An autopilot that itself
/// swaps the turning direction while backing up (ArduRover's PILOT_STEER_TYPE 0 and 2) gets the steering swapped
/// too while the vehicle moves, which leaves the turns as they are when driving front first.
namespace ReverseDrive {
enum Mode
{
    Off = 0,
    Throttle,             ///< The turning direction does not depend on the throttle
    ThrottleAndSteering,  ///< The autopilot swaps the turning direction while the throttle is negative
    Paddles,              ///< Two paddles (PILOT_STEER_TYPE 1): "steer" is the left side, "throttle" the right one
};

/// The autopilot takes a small throttle for none (its dead zone, 20-30 us of 500) and then turns on the spot
/// without swapping anything: below this share of the stroke the throttle is sent as none
constexpr double kThrottleRest = 0.08;

/// The ArduRover parameter behind the modes
constexpr const char* kSteerTypeParameter = "PILOT_STEER_TYPE";

constexpr Mode modeForSteerType(int steerType)
{
    return (steerType == 3) ? Throttle : ((steerType == 1) ? Paddles : ThrottleAndSteering);
}

/// @p steer and @p throttle as the pilot gives them, -1..1; changed into what the vehicle is to be sent
template <typename Real>
void apply(int mode, Real& steer, Real& throttle)
{
    if (mode == Off) {
        return;
    }
    if (mode == Paddles) {
        const Real left = steer;
        steer = -throttle;
        throttle = -left;
        return;
    }
    if (mode == ThrottleAndSteering) {
        if (std::abs(throttle) < static_cast<Real>(kThrottleRest)) {
            throttle = 0;
            return;
        }
        steer = -steer;
    }
    throttle = -throttle;
}
}  // namespace ReverseDrive
