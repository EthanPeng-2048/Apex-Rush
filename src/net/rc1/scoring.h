#pragma once

// RC1 scoring (system-rc1.md §7): host-only lap / position / finish from
// owner-reported samples on the step axis. lapHint is ignored. Crossing time
// uses step-label linear interpolation, never packet arrival time.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "net/rc1/step.h"
#include "net/rc1/wire.h"

namespace apex::net::rc1 {

// One authority sample pushed into the score ring.
struct ScoreSample {
    std::uint32_t step = 0;
    float progressM = 0.f;   // arc length along centerline (track-provided)
    float speedMps = 0.f;
    std::uint8_t finished = 0;
    std::uint8_t retired = 0;
};

// Per-seat ring of recent samples (K=32 local constant, §7).
class ScoreRing {
public:
    static constexpr std::size_t kCapacity = 32;

    void Clear() { n_ = 0; head_ = 0; }

    // Push only if step is newer than the newest sample (monotone, §7).
    bool Push(const ScoreSample& s) {
        if (n_ > 0) {
            const auto& newest = At(n_ - 1);
            if (!Newer(s.step, newest.step)) return false;
        }
        if (n_ < kCapacity) {
            buf_[(head_ + n_) % kCapacity] = s;
            ++n_;
        } else {
            buf_[head_] = s;
            head_ = (head_ + 1) % kCapacity;
        }
        return true;
    }

    std::size_t Size() const { return n_; }
    bool Empty() const { return n_ == 0; }

    // Index 0 = oldest, Size()-1 = newest.
    const ScoreSample& At(std::size_t i) const {
        return buf_[(head_ + i) % kCapacity];
    }

    const ScoreSample& Newest() const { return At(n_ - 1); }

    // Find the sample with step <= `step` (newest such), if any.
    std::optional<ScoreSample> SampleAtOrBefore(std::uint32_t step) const {
        std::optional<ScoreSample> best;
        for (std::size_t i = 0; i < n_; ++i) {
            const auto& s = At(i);
            if (Newer(step, s.step) || step == s.step) best = s;
        }
        return best;
    }

private:
    std::array<ScoreSample, kCapacity> buf_{};
    std::size_t n_ = 0;
    std::size_t head_ = 0;
};

// Linear progress across a lap boundary (arc-length wrap).
// `lapM` = track length; crossing when progress wraps from near lapM to near 0.
// Returns interpolated step of the crossing when both sides of the wrap are in
// [prev, curr]; otherwise nullopt.
struct CrossEvent {
    std::uint32_t step = 0;       // interpolated label
    float fraction = 0.f;         // 0..1 within the step interval
    std::uint8_t lapDelta = 1;    // usually 1
};

// Detect a forward wrap between two consecutive samples.
// prev/curr are consecutive in step order (prev.step < curr.step).
inline std::optional<CrossEvent> DetectWrap(const ScoreSample& prev, const ScoreSample& curr,
                                            float lapM) {
    if (lapM <= 0.f) return std::nullopt;
    if (!Newer(curr.step, prev.step)) return std::nullopt;
    // Forward wrap: prev near end, curr near start.
    const bool nearEnd = prev.progressM > lapM * 0.75f;
    const bool nearStart = curr.progressM < lapM * 0.25f;
    if (!(nearEnd && nearStart)) return std::nullopt;
    const float span = (lapM - prev.progressM) + curr.progressM;
    if (span <= 1e-4f) return std::nullopt;
    const float frac = (lapM - prev.progressM) / span;
    CrossEvent ev;
    const auto gap = StepDelta(curr.step, prev.step);
    if (gap <= 0) return std::nullopt;
    ev.step = prev.step + static_cast<std::uint32_t>(
                              static_cast<std::int32_t>(static_cast<float>(gap) * frac));
    ev.fraction = std::clamp(frac, 0.f, 1.f);
    return ev;
}

// Race scoring state for one seat.
struct SeatScore {
    ScoreRing ring{};
    std::uint8_t lap = 0;          // completed laps
    std::uint32_t lastCrossStep = 0;
    std::uint32_t prevCrossStep = 0;
    bool hasCross = false;
    std::uint32_t raceStartStep = 0;
    bool finished = false;
    std::uint8_t finishPos = 0;
    std::uint32_t bestLapMs = 0;
    std::uint32_t lastLapMs = 0;
};

// Convert step delta to ms given dt (for lap times only; labels stay on step).
inline std::uint32_t StepsToMs(std::uint32_t steps, float dt) {
    if (dt <= 0.f) return 0;
    const double ms = static_cast<double>(steps) * static_cast<double>(dt) * 1000.0;
    if (ms <= 0.0) return 0;
    if (ms > 4'000'000.0) return 4'000'000u;
    return static_cast<std::uint32_t>(ms);
}

// Host-side scorer: folds CarReport samples into per-seat lap state.
// Track geometry (lapM, progress) is supplied by the game when pushing.
class HostScorer {
public:
    void Configure(float lapM, float dt, std::uint8_t totalLaps, std::uint32_t startStep) {
        lapM_ = lapM;
        dt_ = dt;
        totalLaps_ = totalLaps == 0 ? 3 : totalLaps;
        startStep_ = startStep;
        for (auto& s : seats_) {
            s = SeatScore{};
            s.raceStartStep = startStep;
        }
        finishOrder_.clear();
    }

    void ResetSeat(std::uint8_t seat) {
        if (seat >= kMaxCars) return;
        const auto start = seats_[seat].raceStartStep;
        seats_[seat] = SeatScore{};
        seats_[seat].raceStartStep = start;
    }

    // Ingest one authority sample. Returns lap/finish events to broadcast.
    struct OutEvent {
        enum Kind : std::uint8_t { None = 0, Lap, Finish } kind = None;
        std::uint8_t seat = 0;
        std::uint8_t lap = 0;
        std::uint8_t position = 0;
        std::uint32_t step = 0;
        std::uint32_t lapMs = 0;
        std::uint32_t bestMs = 0;
    };

    std::vector<OutEvent> OnSample(std::uint8_t seat, const ScoreSample& sample) {
        std::vector<OutEvent> out;
        if (seat >= kMaxCars || lapM_ <= 0.f) return out;
        auto& st = seats_[seat];
        if (st.finished) return out;

        const ScoreSample prevNewest = st.ring.Empty() ? ScoreSample{} : st.ring.Newest();
        const bool had = !st.ring.Empty();
        if (!st.ring.Push(sample)) return out;
        if (!had) return out;

        const auto cross = DetectWrap(prevNewest, sample, lapM_);
        if (!cross) return out;

        // Ignore wraps before green (§6.1 grid lock — progress may jitter).
        if (Newer(startStep_, cross->step) || cross->step == startStep_) return out;
        // One lap per crossing; ignore if we already counted this step.
        if (st.hasCross && !Newer(cross->step, st.lastCrossStep)) return out;

        st.hasCross = true;
        const std::uint32_t from = st.lap == 0 ? st.raceStartStep : st.prevCrossStep;
        st.lastCrossStep = cross->step;
        ++st.lap;

        OutEvent ev;
        ev.kind = OutEvent::Lap;
        ev.seat = seat;
        ev.lap = st.lap;
        ev.step = cross->step;
        const std::uint32_t delta = StepDelta(cross->step, from);
        ev.lapMs = StepsToMs(delta, dt_);
        st.lastLapMs = ev.lapMs;
        if (st.bestLapMs == 0 || ev.lapMs < st.bestLapMs) st.bestLapMs = ev.lapMs;
        ev.bestMs = st.bestLapMs;
        st.prevCrossStep = cross->step;
        out.push_back(ev);

        if (st.lap >= totalLaps_) {
            st.finished = true;
            st.finishPos = static_cast<std::uint8_t>(finishOrder_.size() + 1);
            finishOrder_.push_back(seat);
            OutEvent fin;
            fin.kind = OutEvent::Finish;
            fin.seat = seat;
            fin.position = st.finishPos;
            fin.step = cross->step;
            fin.lap = st.lap;
            fin.lapMs = ev.lapMs;
            fin.bestMs = st.bestLapMs;
            out.push_back(fin);
        }
        return out;
    }

    const SeatScore& Seat(std::uint8_t seat) const { return seats_[seat]; }
    std::uint8_t TotalLaps() const { return totalLaps_; }
    float LapM() const { return lapM_; }
    bool AllFinished() const {
        std::uint8_t n = 0;
        for (std::uint8_t s = 0; s < kMaxCars; ++s) {
            if (seats_[s].finished) ++n;
        }
        return n > 0 && n == activeSeats_;
    }
    void SetActiveSeats(std::uint8_t n) { activeSeats_ = n == 0 ? 1 : n; }
    const std::vector<std::uint8_t>& FinishOrder() const { return finishOrder_; }

    // Live position ranking by (finished desc, lap desc, progress desc, seat asc).
    struct Ranking {
        std::uint8_t seat = 0;
        std::uint8_t position = 0;
        std::uint8_t lap = 0;
        float progressM = 0.f;
    };
    std::vector<Ranking> LiveOrder() const {
        std::vector<Ranking> r;
        for (std::uint8_t s = 0; s < kMaxCars; ++s) {
            if (seats_[s].ring.Empty() && !seats_[s].finished) continue;
            Ranking e;
            e.seat = s;
            e.lap = seats_[s].lap;
            e.progressM = seats_[s].ring.Empty() ? 0.f : seats_[s].ring.Newest().progressM;
            r.push_back(e);
        }
        std::stable_sort(r.begin(), r.end(), [&](const Ranking& a, const Ranking& b) {
            const auto& sa = seats_[a.seat];
            const auto& sb = seats_[b.seat];
            if (sa.finished != sb.finished) return sa.finished > sb.finished;
            if (sa.finishPos != sb.finishPos && sa.finished && sb.finished)
                return sa.finishPos < sb.finishPos;
            if (a.lap != b.lap) return a.lap > b.lap;
            if (a.progressM != b.progressM) return a.progressM > b.progressM;
            return a.seat < b.seat;
        });
        for (std::size_t i = 0; i < r.size(); ++i) {
            r[i].position = static_cast<std::uint8_t>(i + 1);
        }
        return r;
    }

private:
    std::array<SeatScore, kMaxCars> seats_{};
    std::vector<std::uint8_t> finishOrder_{};
    float lapM_ = 0.f;
    float dt_ = 1.f / 240.f;
    std::uint8_t totalLaps_ = 3;
    std::uint32_t startStep_ = 0;
    std::uint8_t activeSeats_ = 1;
};

}  // namespace apex::net::rc1
