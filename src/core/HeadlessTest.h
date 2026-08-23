#pragma once

// Headless/scripted test mode (--headless-test <scenario>.ini).
//
// Wires a deterministic, windowless run of the real game loop for the
// fidelity harness: a fixed-fps dt is injected into CTimer::Update(),
// input is fed from a scripted sequence instead of a live pad, and the
// tracked entity's state is sampled once per logical tick to a binary
// trace file. See .planning/phases/02-harness-de-fidelidad/02-01-PLAN.md.

#include "Pad.h"

// Path to the scenario .ini passed via -headless-test <path>. Points
// directly at the argv[] string for the lifetime of the process - not
// copied.
extern const char *gHeadlessScenarioPath;

// Forced per-tick frame time in milliseconds, derived from the scenario's
// fps= (or the --fps CLI override). Defaults to 30 fps equivalent.
extern float gHeadlessForcedFrameTimeMs;

// --fps <n> CLI override, parsed in skeleton.cpp's rsPreInitCommandLine.
// 0.0f means "no override, use the scenario's fps= value".
extern float gHeadlessFpsOverride;

// Scripted input for the current tick, applied by CPad::UpdatePads() when
// gbHeadlessTest is set.
extern CControllerState gHeadlessCurrentInput;

// Runs the scripted scenario at gHeadlessScenarioPath to completion, then
// sets RsGlobal.quit = TRUE. Called from the platform GS_PLAYING_GAME
// dispatch (win.cpp / glfw.cpp) instead of the normal idle/render path.
void HeadlessTestLoop(void);
