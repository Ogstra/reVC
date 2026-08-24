# reVC Architecture: Fixed-Tick Simulation

**Status:** Implemented (Phases 3-5 of the "Física correcta a alto framerate" milestone).
**Audience:** Contributors and upstream mergers who need to understand what changed, why, and what is still unverified in this development environment.

## Overview

reVC simulates gameplay physics at a fixed 30Hz tick, decoupled from render framerate, with a purely cosmetic render-side extrapolation applied on top — never a deferred interpolation, and never any added input lag. See [`docs/decisions/0001-no-timestep-multipliers.md`](decisions/0001-no-timestep-multipliers.md) for why the previously attempted approach (scaling forces by `CTimer::GetTimeStepFix()` at five call sites) was reverted and is not repeated here; this document only covers the fixed-tick architecture that replaced it.

## Tick loop

`CTimer::Update()` derives how many logical ticks to run this render frame from an accumulator, not from the render framerate directly [VERIFIED: `src/core/Timer.cpp:107-120`]:

```cpp
// count frames as if we're running at 30 fps
m_LogicalFramesPassed = 0;
ms_dFrameTimeLogicalResidual += dblUpdInMs;
while (ms_dFrameTimeLogicalResidual >= 1000.0 / 30.0) {
    ms_dFrameTimeLogicalResidual -= 1000.0 / 30.0;
    m_LogicalFramesPassed++;
}
#ifdef FIXED_TIMESTEP_SIM
if (m_LogicalFramesPassed > kMaxTicksPerFrame) {
    m_LogicalFramesPassed = kMaxTicksPerFrame;
    ms_dFrameTimeLogicalResidual = 0.0; // discard overflow — never accumulate into a later frame
}
#endif
m_LogicalFrameCounter += m_LogicalFramesPassed;
```

`kMaxTicksPerFrame = 5` [VERIFIED: `src/core/Timer.cpp:39-43`] caps how much simulated time a single render frame can drain from the accumulator; any residue beyond that cap is discarded rather than carried forward, preventing a long hitch (GC pause, disk stall, alt-tab) from spiraling into an ever-growing tick backlog (the "spiral of death" the accumulator pattern is known for).

The drained tick count (`CTimer::GetLogicalFramesPassed()`) then drives a `for` loop over `CGame::Process()` in `Idle()` [VERIFIED: `src/core/main.cpp:1555-1566`]:

```cpp
#ifdef FIXED_TIMESTEP_SIM
{
    uint32 ticksThisFrame = CTimer::GetLogicalFramesPassed(); // already capped inside CTimer::Update()
    for (uint32 i = 0; i < ticksThisFrame; i++)
    {
        CGame::Process();
        CTimer::SetFrameCounter(CTimer::GetFrameCounter() + 1);
    }
}
#else
CGame::Process();
#endif
```

`HeadlessTestLoop()` mirrors this exact loop structure for the fidelity harness [VERIFIED: `src/core/HeadlessTest.cpp:434-538`]: input is sampled once per outer (render-cadence) iteration, before that iteration's ticks run — never once per tick — matching `Idle()`'s cadence exactly, with per-tick trace-record writes so headless runs and real `Idle()` runs execute physics identically tick-for-tick. (Prior to the v1.0 milestone audit this loop sampled input once per tick instead; found by `gsd-integration-checker` and fixed, since the two cadences only diverge when more than one tick runs per frame — exactly FID-03's 20/15fps regime.)

## Forced 30Hz dt during simulation

Beyond running `CGame::Process()` N times per frame, `CTimer::Update()` also forces the *value* `ms_fTimeStep` reads back to the 30Hz-equivalent constant while not paused [VERIFIED: `src/core/Timer.cpp:135-153`]:

```cpp
#ifdef FIXED_TIMESTEP_SIM
SetTimeStepRender(GetIsPaused() ? 0.0f : (frameTime / 1000.0f * 50.0f));
if (!GetIsPaused())
    SetTimeStep(GetDefaultTimeStep()); // force the 30 FPS-equivalent dt during simulation (SIM-05)
#endif
...
ms_fTimeStepNonClipped = ms_fTimeStep;
#ifdef FIXED_TIMESTEP_SIM
ms_fTimeStepRenderNonClipped = ms_fTimeStepRender;
#endif
```

`GetDefaultTimeStep()` returns `50.0f / 30.0f` and `GetTimeStepFix()` returns `GetTimeStep() / GetDefaultTimeStep()` [VERIFIED: `src/core/Timer.h:88-89`]. Once `ms_fTimeStep` is pinned to `GetDefaultTimeStep()` whenever the simulation is not paused, `GetTimeStepFix()` reduces to `GetDefaultTimeStep() / GetDefaultTimeStep() == 1.0f` unconditionally — it can no longer vary with render framerate. Likewise `ms_fTimeStepNonClipped` is assigned from the already-forced `ms_fTimeStep` on the very next line, so `GetTimeStepNonClipped()` is equally pinned.

This matters because these two accessors are exactly the ones that fed the five reverted commits of ADR 0001 (vehicle grip, wheel spin, boat control, push force). Their active call sites today are:

- `src/vehicles/Automobile.cpp:1064` — `rearBrake = 20000.0f * CTimer::GetTimeStepFix();`
- `src/vehicles/Bike.cpp:887` — same pattern, handbrake rear brake force.
- `src/vehicles/Vehicle.cpp:904` and `:1067` — `brake *= CTimer::GetTimeStepFix();` (two overloads of the same wheel-brake calculation).
- `src/peds/PedFight.cpp:3929,3932,3935` — three `CTimer::GetTimeStepNonClipped() * 0.02f * ...` blend-delta terms in ped animation blending.
- `src/peds/PlayerPed.cpp:1315` — `m_fAttackButtonCounter += CTimer::GetTimeStepNonClipped();`

All of these run inside `CGame::Process()` (directly or via functions it calls), i.e. inside the fixed-tick loop above. Under `FIXED_TIMESTEP_SIM` every one of them reads a value that is constant while unpaused, so the risk category that motivated ADR 0001 is closed by construction — no call site above needed to be edited. The pattern only reopens if a *new* call site reads `GetTimeStep()`/`GetTimeStepFix()`/`GetTimeStepNonClipped()` from code that runs *outside* the tick (e.g. directly from `Idle()`); such code should use `GetTimeStepRender()` instead (see next section).

## Render-side presentation

Two things are sampled once per render frame instead of once per simulation tick, because they should track wall-clock render cadence, not simulated time:

- **Input and camera.** `CPad::UpdatePads()` runs in `Idle()` before the tick loop [VERIFIED: `src/core/main.cpp:1533`, LAT-01], and `TheCamera.Process()` runs in `Idle()` after the tick loop using `CTimer::GetTimeStepRender()` internally rather than the simulation's fixed dt [VERIFIED: `src/core/main.cpp:1570-1578`, LAT-03]. `GetTimeStepRender()` is declared unconditionally (Pattern 4 below) so callers never need their own guard [VERIFIED: `src/core/Timer.h:29-45`].
- **Extrapolation.** `CRenderer::ExtrapolateVisibleEntities()` applies a cosmetic positional/rotational offset — derived from `CTimer::GetLogicalFrameFraction()`, the fraction of a tick elapsed since the last one executed — on top of each visible vehicle/ped's already-synced RW matrix, once per render frame [VERIFIED: `src/renderer/Renderer.cpp:135-182`]. It is applied via `CopyToRwMatrix` onto the RW frame only, never onto `phys->GetMatrix()`/`m_matrix` — the physics state the next tick integrates from is untouched, so the offset cannot accumulate error into the simulation. It is explicitly suppressed for any entity with `bHasCollided` set, avoiding visible penetration/snap-back on the same frame a collision resolves.

Because the offset is computed and drawn within the render frame that immediately follows the input/camera sample, there is no added latency: the frame you see reflects the input you just gave, extrapolated forward by a fraction of a tick, not a frame delayed by an interpolation buffer.

## Fidelity verification procedure (FID-01/02/03/04)

The harness built in Phase 2 (`fidelity-compare`, 7 VAL-06 scenarios, `--headless-test`/`--fps`, per-scenario tolerance read from each `.ini`'s `[tolerance]` section) requires no code changes to test any of these — only the `--fps` parameter varies. The full comparison loop, parameterized by target fps, is:

```powershell
$exe = 'bin/win-amd64-librw_d3d9-oal/Release/reVC.exe'
$compare = 'bin/win-amd64-librw_d3d9-oal/Release/fidelity-compare.exe'
$scenarios = 'auto_accel_brake_skid_ramp','moto_lean_wheelie','boat_wake_turn',
             'heli_hover_pitch','ped_onfoot_walk_run','collision_veh_veh',
             'collision_ped_veh','mission_timing_checkpoint'
foreach ($fps in 60,144,20,15) {
  foreach ($scenario in $scenarios) {
    & $exe --headless-test "scenarios/$scenario.ini" --fps 30
    Copy-Item "scenarios/$scenario.trace" "scenarios/${scenario}_30.trace"
    & $exe --headless-test "scenarios/$scenario.ini" --fps $fps
    Copy-Item "scenarios/$scenario.trace" "scenarios/${scenario}_$fps.trace"
    & $compare "scenarios/${scenario}_30.trace" "scenarios/${scenario}_$fps.trace" `
        --tolerance "scenarios/$scenario.ini"
  }
}
```

This covers FID-01 (144 FPS), FID-02 (60 FPS), and FID-03 (20/15 FPS, exercising the low-framerate symmetry of the accumulator) against all 7 VAL-06 scenarios plus the FID-04 mission-timing scenario in one parameterized sweep. For FID-04, "same timing" means identical `ticksExecuted`/`TraceRecord.tick` counts between the 30 FPS baseline run and the target-fps run, not wall-clock duration — the same mechanism `fidelity-compare` already uses since Phase 2.

**This procedure has not been executed with real numeric output in this environment** — there are no real GTA:VC assets available (`data/main.scm`, `.img`, `.col`, level `.dat`), so `InitialiseGame()` cannot complete and `HeadlessTestLoop()` is never reached. This is the same blocker recorded since Phase 1, tracked in `.planning/WINDOWS.md` (see entries 1, 3, 4, and 6 for the exact pending commands). No divergence figure is reported here because none has been measured.

What *is* established, independent of running the harness, is the static audit above: the known framerate-dependence vector (`GetTimeStepFix()`/`GetTimeStepNonClipped()` in vehicle physics and ped animation) is neutralized by construction under `FIXED_TIMESTEP_SIM`, and the accumulator handles `N=0` ticks per frame (FID-03's low-fps case) as its ordinary path, not a special case (see next section for the accumulator detail and Timer.cpp:107-113 above). The numeric confirmation remains the harness run above, once assets exist.

## FIXED_TIMESTEP_SIM guard inventory (FORK-01)

Re-confirmed by grep in this task:

```
grep -rn "#ifdef FIXED_TIMESTEP_SIM\|#ifndef FIXED_TIMESTEP_SIM" src/ | wc -l   # -> 23
grep -rl "FIXED_TIMESTEP_SIM" src/ | wc -l                                      # -> 10
```

Matches the count `05-RESEARCH.md` recorded (23 `#ifdef`/`#ifndef` blocks; its Code Examples table lists 24 rows because it additionally includes the single unconditional `#define FIXED_TIMESTEP_SIM` in `config.h`, which is not itself an `#ifdef`/`#ifndef` block). No drift.

| File | `#ifdef`/`#ifndef` blocks | Notes |
|------|---:|-------|
| `src/core/config.h` | 0 (1 `#define` at line 281) | The single flag definition, alongside `FIX_BUGS`; both are plain unconditional `#define`s, no platform `#ifdef`. |
| `src/core/Timer.h` | 2 | Field declarations (14) and `GetTimeStepRender()` family with unconditional-alias `#else` (29) — Pattern 4. |
| `src/core/Timer.cpp` | 9 | The largest concentration: field defs, `kMaxTicksPerFrame`, accumulator cap, forced-dt block, render-timestep floor/clamp/non-clipped mirror, chase-cam override, and the `#ifndef` guarding the old `m_FrameCounter++` site. Expected — this is the function the architecture replaces. |
| `src/core/main.cpp` | 4 | `ProcessSteerAngleRender()` call (1535), the N-tick loop (1555), `TheCamera.Process()` call (1570), `ExtrapolateVisibleEntities()` call (1632) — each a short call-site wrapper in `Idle()`, not intercalated into unrelated logic. |
| `src/core/Game.cpp` | 1 | `#ifndef` at line 951 preserving the old camera call site intact (BASE-01), never deleted. |
| `src/core/HeadlessTest.cpp` | 1 (`#ifdef`/`#else` pair) | Largest single block by line count (~100 lines, `434-540`), but fully confined to `HeadlessTestLoop()` — the harness's own mirror of the tick loop, not touching shared code. |
| `src/renderer/Renderer.h` | 1 | Declaration of `ExtrapolateVisibleEntities()`. |
| `src/renderer/Renderer.cpp` | 1 | The entire `ExtrapolateOneEntity()`/`ExtrapolateVisibleEntities()` pair (135-182), self-contained new functions, not interleaved into existing render code. |
| `src/vehicles/Vehicle.h` | 2 | Field declarations (196) and `ProcessSteerAngleRender()`/`GetSteerAngleRender()` decl with unconditional alias (300) — Pattern 4. |
| `src/vehicles/Vehicle.cpp` | 2 | Constructor field init (78) and the entire `ProcessSteerAngleRender()` function body (221), self-contained. |

No block exceeds the scope of a single function or a handful of lines, with the two expected exceptions noted above (`Timer.cpp`, being the function the architecture replaces, and `HeadlessTest.cpp`'s `HeadlessTestLoop()` mirror). Every symbol consumed outside its own file (`GetTimeStepRender()`, `GetSteerAngleRender()`, `GetTimeStepRenderNonClippedInMilliseconds()`) uses the unconditional-declaration-with-internal-guard pattern (Pattern 4 below), so no downstream consumer (e.g. `Automobile.cpp`/`Bike.cpp` reading `GetSteerAngleRender()`) needs its own `#ifdef FIXED_TIMESTEP_SIM`.

### Pattern 4: unconditional aliasing

A symbol consumed outside its own subsystem is declared **without** an `#ifdef` in the header, with two internal bodies selected by the flag — e.g.:

```cpp
#ifdef FIXED_TIMESTEP_SIM
static const float &GetTimeStepRender(void) { return ms_fTimeStepRender; }
#else
static const float &GetTimeStepRender(void) { return GetTimeStep(); }
#endif
```

[VERIFIED: `src/core/Timer.h:29-45`]. This means callers of `GetTimeStepRender()` (e.g. `Cam.cpp`/`Camera.cpp`, ~76 call sites migrated in Phase 4) never carry their own `#ifdef FIXED_TIMESTEP_SIM` — the guard is confined to the one declaration site. The same shape repeats for `CVehicle::GetSteerAngleRender()` [VERIFIED: `src/vehicles/Vehicle.h:300-320`], with one addition inside its `FIXED_TIMESTEP_SIM` branch: `ProcessSteerAngleRender()` (`main.cpp:1535`) only ever populates `m_fSteerAngleRender` for `FindPlayerVehicle()`, so `GetSteerAngleRender()` falls back to the physics-tick `m_fSteerAngle` for any vehicle where `GetStatus() != STATUS_PLAYER` — otherwise every AI-driven car/bike would read a value frozen at its constructor default (0.0f), rendering front wheels permanently un-steered game-wide. Found and fixed during the v1.0 milestone audit (`gsd-integration-checker`). Known minor residual: the guard keys off `GetStatus() == STATUS_PLAYER`, not off "is this the vehicle `ProcessSteerAngleRender()` ran on this frame" — during the few transient frames where the player's own vehicle briefly flips to `STATUS_PLAYER_DISABLED` (arrest, remote-control handoff), the fresh render value is momentarily discarded in favor of the coarser physics value, a cosmetic steering-angle snap, never a freeze. Accepted as out of scope for v1.0.

## Platform coverage (PLAT-04/06)

`premake5.lua` declares 18 platform/architecture/backend combinations across four filter blocks [VERIFIED: `premake5.lua:84-117`, re-confirmed by `05-02-SUMMARY.md`]:

| Platform | Combinations | Count |
|----------|--------------|------:|
| Windows | `win-x86-RW34_d3d8-{mss,oal}`, `win-x86-librw_d3d9-{mss,oal}`, `win-x86-librw_gl3_glfw-{mss,oal}`, `win-amd64-librw_d3d9-oal`, `win-amd64-librw_gl3_glfw-oal` | 8 |
| Linux | `linux-{x86,amd64,arm,arm64}-librw_gl3_glfw-oal` | 4 |
| BSD | `bsd-{x86,amd64,arm,arm64}-librw_gl3_glfw-oal` | 4 |
| macOS | `macosx-{arm64,amd64}-librw_gl3_glfw-oal` | 2 |
| **Total** | | **18** |

`CMakeLists.txt` auto-selects `arm64` as the target architecture when configuring on an Apple Silicon host, overridable via `-DCMAKE_OSX_ARCHITECTURES` [VERIFIED: `CMakeLists.txt:8-12`].

**Verification status:**

- **Windows D3D9 amd64 (`win-amd64-librw_d3d9-oal`):** build-verified and code-reviewed across Phases 1-5 in this environment, with `FIXED_TIMESTEP_SIM` defined, toolset v143.
- **Windows GL3/GLFW, Linux (all arches), BSD (all arches), macOS (both arches):** **best-effort — no hardware or headers verified in this environment.** `vendor/glfw` is not vendored locally; the known local-build procedure (download GLFW 3.3.2, unpack, pass `--glfwdir64=<dir>` to `premake5`) is documented and referenced by CI [VERIFIED: `.github/workflows/reVC_msvc_amd64.yml:9-12,37`], but has not been executed in this session. Note: the `if:` condition gating that CI step is pre-existing and was not touched by Phase 5 (out of this phase's scope — see CONTEXT.md); it has not been verified to evaluate correctly, so "referenced by CI" is not itself evidence the step runs as intended. This is explicitly **not** "unsupported" — the declaration, the build system, and (for GL3/GLFW) the exact acquisition procedure all exist; what is missing is hardware/headers to run them here, the same standard applied to PLAT-05 in Phase 2.

**PLAT-06 (same battery, same tolerance, per platform):** this is a structural conclusion, not a measured one. The harness (`HeadlessTest.cpp`, `fidelity-compare`) contains no platform-specific code path — confirmed as PLAT-01 in Phase 3 — so "the same VAL-06 battery at the same per-scenario tolerance" is true by construction on any platform where the binary actually runs. This is not a claim that the battery has already run on Linux/macOS/BSD; it is a claim about what happens once it does.

## CI status

Four GitHub Actions workflows are declared: `reVC_msvc_amd64.yml`, `reVC_msvc_x86.yml`, `build-cmake-conan.yml` (multi-OS via Conan), and `build-switch.yml` (Nintendo Switch). 05-02 corrected the `runs-on`/`os` values in the three relevant workflows that referenced retired runner images:

- `reVC_msvc_amd64.yml` / `reVC_msvc_x86.yml`: `runs-on: windows-2019` (retired 2025-06-30) → `windows-2022`.
- `build-cmake-conan.yml`: active Linux matrix entry `os: 'ubuntu-18.04'` (retired 2023-04-03) → `'ubuntu-22.04'`; the commented-out `ubuntu-18.04` entry and `build-switch.yml` (`ubuntu-latest`, not retired) were left untouched.

`gh api repos/Ogstra/reVC/actions/runs` reports `total_count: 0` — **these workflows have never run in this fork.** The corrections above make the declared CI configuration honest about what it *would* run if triggered; they are not evidence that any platform builds successfully via CI. The `0` run count must never be read as "CI green" — it means CI has not produced any evidence at all, positive or negative, in either direction.

## Running the full harness once real assets are available

This is the single consolidated procedure for validating everything documented above, once `data/main.scm`/`.img`/`.col`/level `.dat` are present in `gamefiles/`:

1. **Build.** `premake5 vs2019 --with-librw` (or the relevant `premake-vsXXXX.cmd`), then `msbuild build/reVC.sln /property:Configuration=Release /property:Platform=win-amd64-librw_d3d9-oal`, toolset v143, `FIXED_TIMESTEP_SIM` defined (the default per `config.h:281`).
2. **Scenarios.** The 7 VAL-06 scenarios (`auto_accel_brake_skid_ramp`, `moto_lean_wheelie`, `boat_wake_turn`, `heli_hover_pitch`, `ped_onfoot_walk_run`, `collision_veh_veh`, `collision_ped_veh`) plus `mission_timing_checkpoint` (FID-04, Phase 5).
3. **Run and compare.** `reVC.exe --headless-test scenarios/<scenario>.ini --fps <N>` for `N` in `{30 (baseline), 60, 144, 20, 15}`, then `fidelity-compare <baseline>.trace <target>.trace --tolerance scenarios/<scenario>.ini` for each pair — see the exact PowerShell loop in "Fidelity verification procedure" above.
4. **Determinism.** Run the same scenario 5 times consecutively at a fixed fps and diff the resulting `.trace` files byte-for-byte (VAL-05).
5. **Platform coverage.** Repeat steps 1-4 independently on each platform being verified (Linux amd64, macOS arm64, BSD, Windows GL3/GLFW) — fidelity is compared *within* each platform against its own 30 FPS baseline, never across platforms (floating-point arithmetic legitimately differs between x86-64 and arm64).
6. **Visual judgment (LAT-06).** With `FIXED_TIMESTEP_SIM` defined and vsync disabled, subjectively compare the 7 VAL-06 scenarios at 30 FPS vs. 144 FPS for continuity of movement, steering responsiveness, and absence of collision snap-back.

Every one of these steps is currently blocked on real GTA:VC assets and/or non-Windows hardware not available in this development environment. The exact pending state of each is tracked in `.planning/WINDOWS.md` by entry id:

| Id | What's pending |
|----|-----------------|
| 1 | Real `--headless-test` execution + two-run byte-diff determinism (VAL-05, 30/60/144 fps). |
| 2 | VAL-05 5-run determinism check (`tracer_smoke` scenario). |
| 3 | 30 vs 144 FPS divergence baseline across the 7 VAL-06 scenarios. |
| 4 | Post-Phase-3 fidelity measurement + tick-rate verification (PLAT-03). |
| 5 | LAT-06 visual judgment at 144 FPS (continuity, steering delay, collision snap-back). |
| 6 | FID-04 mission-timing scenario execution at 30 vs 60/144/20/15 FPS. |
| 7 | PLAT-04/06 runtime verification on Linux amd64, macOS arm64, BSD, and GL3/GLFW locally on Windows. |

None of these entries are closed by this document — they remain open in `WINDOWS.md`, honestly reflecting that this environment cannot produce the evidence they require.
