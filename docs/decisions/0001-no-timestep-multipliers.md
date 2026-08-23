# 0001: Timestep-multiplier physics fixes reverted

**Status:** Accepted (superseded by the fixed-tick architecture planned for Phases 3-4)
**Date:** 2026-08-22

## Context

The game's physics code integrates state and clamps forces using `CTimer::GetTimeStep()`
directly, tuned around the reference 30 FPS timestep. Running above 30 FPS changes those
`CTimer::GetTimeStep()` values, which changes vehicle grip, wheel spin, boat control response,
and collision push forces in ways that are visibly different from 30 FPS behavior.

## What was tried

Five commits scaled forces and inputs by `Min(CTimer::GetTimeStepFix(), 1.0f)` at five call
sites, attempting to cancel out the high-framerate timestep dependence:

- `ca6e8626` — `src/vehicles/Vehicle.cpp`: wheel grip and slide forces
- `8c03b126` — `src/vehicles/Automobile.cpp`: airborne wheel spin and burnout torque
- `4ace27fd` — `src/vehicles/Bike.cpp`: airborne wheel spin and damping
- `30eb207b` — `src/vehicles/Boat.cpp`: boat control inputs and skimmer impulse
- `70a210b5` — `src/entities/Physical.cpp`: player-on-foot push force against parked/wrecked
  vehicles

All five are reverted as of this decision (revert commits `dc9b1e72`, `d73e1c26`, `146c3da2`,
`d6ef48d1`, `97abffd8`).

## Why it doesn't work

**The clamp problem.** The collision impulse limits in `Physical.cpp` (`CPhysical::ApplyFriction`,
the two overloads at lines 1026 and 1175) are computed as:

```cpp
impulseLimit = adhesiveLimit * CTimer::GetTimeStep();
```

This is a **clamp**, not a linear scale. Scaling the force that feeds into a clamp does not
reproduce the output of that clamp — the clamped result is a nonlinear function of the input,
so a multiplier applied before the clamp does not undo the clamp's own timestep dependence. At
144 FPS, `GetTimeStep()` is roughly 5x smaller than at 30 FPS, shrinking the impulse ceiling by
the same factor; no pre-clamp scale factor restores the 30 FPS trajectory once that ceiling has
been hit.

The same category of problem shows up in `CVehicle::ProcessWheel` /
`ProcessBikeWheel` (`src/vehicles/Vehicle.cpp`): wheel-skid state depends on comparing squared
vs. non-squared and timestepped vs. non-timestepped magnitudes against fixed thresholds. A scale
factor changes the compared values but does not move the threshold, so entry into skid state
still happens at the wrong point relative to 30 FPS behavior. (The reversed upstream comments in
that function already document this as a known-unsolved problem — an earlier attempt to fix the
dependence broke low-FPS behavior, causing jitter at 15 FPS and slow reverse drift at 18 FPS.)

## Why it's asymmetric

`Min(CTimer::GetTimeStepFix(), 1.0f)` is clamped to a maximum of `1.0`. `GetTimeStepFix()` is
`1.0` at exactly 30 FPS and greater than `1.0` above 30 FPS, so the `Min(...)` only ever reduces
the scale factor above 30 FPS — it is a no-op below 30 FPS, where `GetTimeStepFix()` is already
less than `1.0`. The five reverted commits therefore only ever changed behavior above 30 FPS
and left below-30-FPS behavior untouched, which does not satisfy a symmetric "match 30 FPS at
every framerate" goal even where the scaling itself would otherwise be correct.

## What we do instead

A fixed 30 Hz simulation tick, decoupled from render framerate, with extrapolation on the render
path so the game still feels responsive above 30 FPS without introducing input lag. `CTimer`
already contains a validated fixed-tick accumulator (`m_LogicalFramesPassed` /
`m_LogicalFrameCounter`, see `CTimer::Update`) used today by non-physics consumers (audio,
frontend, HUD frame counter); the plan is to extend that same pattern to
`CGame::Process`'s physics stage. See Phases 3-4 of this fork's roadmap for the
implementation, and `FIXED_TIMESTEP_SIM` in `src/core/config.h` for the build-time gate that
will select between the old per-call-site timestep code and the new fixed-tick path during the
transition.

## Links

- Reverted commits: `ca6e8626`, `8c03b126`, `4ace27fd`, `30eb207b`, `70a210b5`
- Revert commits: `dc9b1e72`, `d73e1c26`, `146c3da2`, `d6ef48d1`, `97abffd8`
