#pragma once

// Fixed-timestep accumulator (DESIGN.md 3.1).
//
// This class is the boundary between wall-clock time and simulation time. It is
// the ONLY place in the engine that touches frame delta: it converts real time
// into a whole number of 60 Hz ticks plus an interpolation alpha. Simulation
// code below this line never sees a delta.
//
// timeScale lives here rather than in the simulation so slow-motion (Super
// Strike flourishes, Perfect-Shot dips) stretches wall time per tick without
// altering the tick sequence — which is why slow-mo cannot desync a replay or,
// in Phase 8, a netplay session.

#include "footie/core/time.h"

namespace fb {

class FixedTimestep {
public:
    // Beyond this many catch-up ticks in one frame we drop the backlog instead of
    // trying to catch up: the game visibly slows rather than spiralling into an
    // ever-growing tick debt it can never pay off.
    static constexpr int kMaxCatchUpTicks = 5;

    struct Step {
        int ticks = 0;          // how many simulation ticks to run this frame
        float alpha = 0.0f;     // [0,1) interpolation between previous and current tick
        bool clamped = false;   // true when the spiral clamp discarded time
    };

    // realDt is unscaled wall-clock seconds since the previous frame.
    Step advance(double realDt) {
        // Guard against a debugger pause or a hitching first frame injecting a
        // huge delta before the clamp gets a chance to look at it.
        if (realDt > kMaxFrameDt) realDt = kMaxFrameDt;
        if (realDt < 0.0) realDt = 0.0;

        accumulator_ += realDt * timeScale_;

        Step step;
        while (accumulator_ >= kTickDt) {
            if (step.ticks >= kMaxCatchUpTicks) {
                accumulator_ = 0.0;
                step.clamped = true;
                break;
            }
            accumulator_ -= kTickDt;
            ++step.ticks;
        }

        step.alpha = static_cast<float>(accumulator_ / kTickDt);
        return step;
    }

    // 1.0 is real time; 0.35 is the Super Strike dip; 0.0 is a hard pause.
    void setTimeScale(double scale) { timeScale_ = scale < 0.0 ? 0.0 : scale; }
    double timeScale() const { return timeScale_; }

    // Drops accumulated time — call when resuming from a pause or loading a
    // match so the first frame does not run a burst of catch-up ticks.
    void resetAccumulator() { accumulator_ = 0.0; }

    double accumulator() const { return accumulator_; }

private:
    static constexpr double kMaxFrameDt = 0.25;

    double accumulator_ = 0.0;
    double timeScale_ = 1.0;
};

}  // namespace fb
