#include "common.h"

#include "HeadlessTest.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define MINI_CASE_SENSITIVE
#include "ini.h"

#include "General.h"
#include "Timer.h"
#include "Game.h"
#include "Lists.h"
#include "PlayerInfo.h"
#include "PlayerPed.h"

#include "../../tools/trace_format.h"

// Globals declared in HeadlessTest.h.
const char *gHeadlessScenarioPath;
float gHeadlessForcedFrameTimeMs = 1000.0f / 30.0f;
float gHeadlessFpsOverride = 0.0f;
CControllerState gHeadlessCurrentInput;

namespace {

struct FieldMap
{
	const char *name;
	int16 CControllerState::*field;
};

const FieldMap kFieldMap[] = {
	{ "LeftStickX",     &CControllerState::LeftStickX },
	{ "LeftStickY",     &CControllerState::LeftStickY },
	{ "RightStickX",    &CControllerState::RightStickX },
	{ "RightStickY",    &CControllerState::RightStickY },
	{ "LeftShoulder1",  &CControllerState::LeftShoulder1 },
	{ "LeftShoulder2",  &CControllerState::LeftShoulder2 },
	{ "RightShoulder1", &CControllerState::RightShoulder1 },
	{ "RightShoulder2", &CControllerState::RightShoulder2 },
	{ "DPadUp",         &CControllerState::DPadUp },
	{ "DPadDown",       &CControllerState::DPadDown },
	{ "DPadLeft",       &CControllerState::DPadLeft },
	{ "DPadRight",      &CControllerState::DPadRight },
	{ "Start",          &CControllerState::Start },
	{ "Select",         &CControllerState::Select },
	{ "Square",         &CControllerState::Square },
	{ "Triangle",       &CControllerState::Triangle },
	{ "Cross",          &CControllerState::Cross },
	{ "Circle",         &CControllerState::Circle },
	{ "LeftShock",      &CControllerState::LeftShock },
	{ "RightShock",     &CControllerState::RightShock },
	{ "NetworkTalk",    &CControllerState::NetworkTalk },
};
const size_t kFieldMapCount = sizeof(kFieldMap) / sizeof(kFieldMap[0]);

// Parses one scripted-input line ("LeftStickY=-128 Cross=255") into a
// CControllerState. Unrecognized field names are ignored (Threat T-02-02
// - never writes outside CControllerState because assignment is always by
// known field name, never by raw offset); a non-numeric value falls back
// to 0 instead of reading garbage.
CControllerState ParseInputLine(const std::string &line)
{
	CControllerState state = {};

	size_t pos = 0;
	while (pos < line.size())
	{
		while (pos < line.size() && isspace((unsigned char)line[pos]))
			pos++;
		if (pos >= line.size())
			break;

		size_t tokenStart = pos;
		while (pos < line.size() && !isspace((unsigned char)line[pos]))
			pos++;
		std::string token = line.substr(tokenStart, pos - tokenStart);

		size_t eq = token.find('=');
		if (eq == std::string::npos)
			continue;

		std::string name = token.substr(0, eq);
		std::string value = token.substr(eq + 1);

		for (size_t i = 0; i < kFieldMapCount; i++)
		{
			if (name == kFieldMap[i].name)
			{
				char *endPtr = nil;
				long v = strtol(value.c_str(), &endPtr, 10);
				if (endPtr == value.c_str())
					v = 0;
				state.*(kFieldMap[i].field) = (int16)v;
				break;
			}
		}
	}

	return state;
}

// Replaces the extension of a scenario path with newExt, e.g.
// "scenarios/tracer_smoke.ini" + ".trace" -> "scenarios/tracer_smoke.trace".
std::string DeriveSiblingPath(const std::string &iniPath, const char *newExt)
{
	std::string base = iniPath;
	size_t dot = base.find_last_of('.');
	size_t slash = base.find_last_of("/\\");
	if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
		base = base.substr(0, dot);
	return base + newExt;
}

} // namespace

void HeadlessTestLoop(void)
{
	if (gHeadlessScenarioPath == nil)
	{
		printf("HeadlessTestLoop: no scenario path set, aborting.\n");
		exit(1);
	}

	mINI::INIFile scenarioFile(gHeadlessScenarioPath);
	mINI::INIStructure scenarioCfg;
	scenarioFile.read(scenarioCfg);

	mINI::INIMap<std::string> section = scenarioCfg.get("scenario");

	int32 seed = section.has("seed") ? atoi(section.get("seed").c_str()) : 0;
	float fps = section.has("fps") ? (float)atof(section.get("fps").c_str()) : 30.0f;
	int32 ticks = section.has("ticks") ? atoi(section.get("ticks").c_str()) : 0;

	// --fps <n> on the command line overrides the scenario's fps= - lets a
	// single scenario be re-run at 30/60/144 without three separate files.
	if (gHeadlessFpsOverride > 0.0f)
		fps = gHeadlessFpsOverride;

	// T-02-01 (DoS mitigation): bound ticks/fps to a sane range before
	// entering the tick loop or dividing by fps - never loop an
	// unbounded/negative number of ticks, never divide by zero.
	if (ticks < 1 || ticks > 100000 || fps <= 0.0f)
	{
		printf("HeadlessTestLoop: invalid scenario parameters (ticks=%d fps=%f) in '%s', aborting.\n",
			ticks, fps, gHeadlessScenarioPath);
		exit(1);
	}

	std::string inputsPath = DeriveSiblingPath(gHeadlessScenarioPath, ".inputs");
	std::vector<CControllerState> scriptedInputs;
	{
		FILE *inputsFile = fopen(inputsPath.c_str(), "r");
		if (inputsFile != nil)
		{
			char lineBuf[256];
			while (fgets(lineBuf, sizeof(lineBuf), inputsFile) != nil)
			{
				std::string line(lineBuf);
				while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
					line.pop_back();
				scriptedInputs.push_back(ParseInputLine(line));
			}
			fclose(inputsFile);
		}
	}

	CGeneral::SetRandomSeed(seed);

	gHeadlessForcedFrameTimeMs = 1000.0f / fps;

	std::string tracePath = DeriveSiblingPath(gHeadlessScenarioPath, ".trace");
	FILE *traceFile = fopen(tracePath.c_str(), "wb");
	if (traceFile == nil)
	{
		printf("HeadlessTestLoop: failed to open trace output '%s', aborting.\n", tracePath.c_str());
		exit(1);
	}

	TraceFileHeader header = { { 'R', 'V', 'C', 'T' }, 1, 1, (uint32_t)ticks };
	fwrite(&header, sizeof(header), 1, traceFile);

	for (int32 tick = 0; tick < ticks; tick++)
	{
		if (!scriptedInputs.empty())
		{
			size_t idx = (size_t)tick < scriptedInputs.size() ? (size_t)tick : scriptedInputs.size() - 1;
			gHeadlessCurrentInput = scriptedInputs[idx];
		}
		else
		{
			gHeadlessCurrentInput = CControllerState();
		}

		CTimer::Update();
		CGame::Process();

		CPlayerPed *player = FindPlayerPed();

		TraceRecord record;
		memset(&record, 0, sizeof(record));
		record.tick = (uint32_t)tick;
		record.entityId = 0;

		if (player != nil)
		{
			const CVector &pos = player->GetPosition();
			const CVector &right = player->GetRight();
			const CVector &forward = player->GetForward();
			const CVector &up = player->GetUp();
			const CVector &moveSpeed = player->GetMoveSpeed();
			const CVector &turnSpeed = player->GetTurnSpeed();

			record.position[0] = pos.x; record.position[1] = pos.y; record.position[2] = pos.z;
			record.right[0] = right.x; record.right[1] = right.y; record.right[2] = right.z;
			record.forward[0] = forward.x; record.forward[1] = forward.y; record.forward[2] = forward.z;
			record.up[0] = up.x; record.up[1] = up.y; record.up[2] = up.z;
			record.moveSpeed[0] = moveSpeed.x; record.moveSpeed[1] = moveSpeed.y; record.moveSpeed[2] = moveSpeed.z;
			record.turnSpeed[0] = turnSpeed.x; record.turnSpeed[1] = turnSpeed.y; record.turnSpeed[2] = turnSpeed.z;
		}

		fwrite(&record, sizeof(record), 1, traceFile);
	}

	fclose(traceFile);

	RsGlobal.quit = TRUE;
}
