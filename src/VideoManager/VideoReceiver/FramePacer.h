#pragma once

#include <QtCore/QtGlobal>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <optional>

/// When to show frames that arrive unevenly, so that they are shown evenly, as a browser's jitter buffer does.
///
/// Each frame is fed with how long after its time stamp it arrived. The earliest arrival among the last frames is
/// the stream's normal delay; frames are shown that long after their time stamps plus the spread above it within
/// which nearly all of them arrived, held at most a set time longer than the earliest. A frame that comes later than
/// that is shown as it comes. The delay moves by at most a few milliseconds a frame, so a change does not show as a
/// jerk in the motion, and it follows the recent frames only, so a camera clock running fast or slow of this
/// computer's does not make it grow.
class FramePacer
{
public:
    /// @param maxWaitNs the longest a frame is held beyond the earliest arrivals
    explicit FramePacer(qint64 maxWaitNs = 0) : _maxWaitNs(maxWaitNs) {}

    void reset() { *this = FramePacer(_maxWaitNs); }

    /// Whether frames are held on a measured delay, and that delay
    bool paced() const { return _paced; }
    qint64 delayNs() const { return _delayNs; }

    /// @param lateNs how long after its time stamp the frame arrived
    /// @return how long after their time stamps frames are to be shown; nothing while the first frames are measured
    std::optional<qint64> add(qint64 lateNs)
    {
        if (_paced && (std::llabs(lateNs - _delayNs) > kRestartNs)) {
            // The time stamps jumped, or the stream stalled: measure again rather than wait for the old timing
            reset();
        }

        _samples[_next] = lateNs;
        _next = (_next + 1) % kSamples;
        _count = std::min(_count + 1, kSamples);
        if (_count < kLearnFrames) {
            return std::nullopt;
        }

        std::array<qint64, kSamples> sorted{};
        (void) std::copy_n(_samples.begin(), _count, sorted.begin());
        const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(_count);
        const qint64 earliest = *std::min_element(sorted.begin(), end);
        const auto spread = sorted.begin() + static_cast<std::ptrdiff_t>(((_count - 1) * kInTimePercent) / 100);
        std::nth_element(sorted.begin(), spread, end);
        const qint64 targetNs = earliest + std::min((*spread - earliest) + kDecodeMarginNs, _maxWaitNs);

        if (!_paced) {
            _paced = true;
            _delayNs = targetNs;
        } else {
            _delayNs += std::clamp(targetNs - _delayNs, -kStepNs, kStepNs);
        }
        return _delayNs;
    }

    static constexpr size_t kSamples = 100;              ///< Frames the delay is taken from: about 7 s at 15 fps
    static constexpr size_t kLearnFrames = 15;           ///< Frames shown as they come before pacing starts
    static constexpr size_t kInTimePercent = 95;         ///< Share of the frames that are to come in time
    static constexpr qint64 kDecodeMarginNs = 15000000;  ///< Decoding time on top of the arrival spread
    static constexpr qint64 kStepNs = 2000000;           ///< Most the delay moves per frame
    static constexpr qint64 kRestartNs = 2000000000;     ///< A frame this far off the delay starts the measuring again

private:
    std::array<qint64, kSamples> _samples{};
    size_t _next = 0;
    size_t _count = 0;
    qint64 _maxWaitNs = 0;
    qint64 _delayNs = 0;
    bool _paced = false;
};
