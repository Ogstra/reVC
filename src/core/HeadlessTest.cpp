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
#include "Camera.h"
#include "Replay.h"
#include "Lists.h"
#include "PlayerInfo.h"
#include "PlayerPed.h"
#include "World.h"
#include "ModelInfo.h"
#include "ModelIndices.h"
#include "Vehicle.h"
#include "Automobile.h"
#include "Bike.h"
#include "Boat.h"
#include "Heli.h"
#include "Ped.h"
#include "PedType.h"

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

// One entity tracked in the trace: the pre-existing player ped (entityId 0)
// and/or up to kHeadlessMaxSpawnedEntities [spawn]-declared entities
// (entityId 1..N), sampled together every tick.
struct TrackedEntity
{
	CPhysical *physical;
	uint32_t entityId;
};

// [spawn] entityN_model symbolic name -> numeric model ID lookup, covering
// the models used by this plan's VAL-06 scenario battery. A bare numeric
// literal (e.g. "290") is also accepted - see ResolveModelId.
struct ModelNameEntry
{
	const char *name;
	int32 id;
};

const ModelNameEntry kModelNameTable[] = {
	{ "MI_LANDSTAL", MI_LANDSTAL },
	{ "MI_ADMIRAL",  MI_ADMIRAL },
	{ "MI_PCJ600",   MI_PCJ600 },
	{ "MI_SPEEDER",  MI_SPEEDER },
	{ "MI_MAVERICK", MI_MAVERICK },
};
const size_t kModelNameTableCount = sizeof(kModelNameTable) / sizeof(kModelNameTable[0]);

// Resolves an entityN_model value to a numeric model ID: a known symbolic
// name from kModelNameTable, or a bare numeric literal (both forms are
// allowed by the scenario format). Returns -1 if neither form resolves -
// callers must treat -1 as invalid and never construct an entity from it.
int32 ResolveModelId(const std::string &value)
{
	for (size_t i = 0; i < kModelNameTableCount; i++)
	{
		if (value == kModelNameTable[i].name)
			return kModelNameTable[i].id;
	}

	if (value.empty())
		return -1;

	char *endPtr = nil;
	long v = strtol(value.c_str(), &endPtr, 10);
	if (endPtr == value.c_str() || *endPtr != '\0')
		return -1;
	return (int32)v;
}

// T-02-10 (DoS mitigation): validates a model ID is in range AND currently
// loaded before any spawn code dereferences it via CModelInfo::GetModelInfo
// - GetModelInfo() itself does not bounds-check (it is a raw array index),
// so an out-of-range or not-yet-streamed-in id would read/dereference
// garbage instead of failing cleanly.
bool ValidateModelId(int32 id)
{
	if (id < 0 || id >= MODELINFOSIZE)
		return false;
	return CModelInfo::GetModelInfo(id) != nil;
}

// Constructs, places and adds to the world one [spawn] entity (entityN_*)
// from the scenario's [spawn] section. Exits the process with a clear error
// (never silently skips) if the entity's type/model is missing or invalid,
// per T-02-10.
CPhysical *SpawnScenarioEntity(const mINI::INIMap<std::string> &spawnSection, int32 index, const char *scenarioPath)
{
	std::string prefix = "entity" + std::to_string(index) + "_";

	std::string type = spawnSection.has(prefix + "type") ? spawnSection.get(prefix + "type") : "";
	std::string modelStr = spawnSection.has(prefix + "model") ? spawnSection.get(prefix + "model") : "";
	float posX = spawnSection.has(prefix + "pos_x") ? (float)atof(spawnSection.get(prefix + "pos_x").c_str()) : 0.0f;
	float posY = spawnSection.has(prefix + "pos_y") ? (float)atof(spawnSection.get(prefix + "pos_y").c_str()) : 0.0f;
	float posZ = spawnSection.has(prefix + "pos_z") ? (float)atof(spawnSection.get(prefix + "pos_z").c_str()) : 0.0f;
	float heading = spawnSection.has(prefix + "heading") ? (float)atof(spawnSection.get(prefix + "heading").c_str()) : 0.0f;
	// Optional initial velocity (units/tick). Needed for collision scenarios:
	// a spawned vehicle has no driver and no AutoPilot mission, so without an
	// explicit initial SetMoveSpeed() it simply sits still under gravity -
	// this is the only way to give it momentum without depending on AI
	// driving code this plan does not touch.
	float velX = spawnSection.has(prefix + "vel_x") ? (float)atof(spawnSection.get(prefix + "vel_x").c_str()) : 0.0f;
	float velY = spawnSection.has(prefix + "vel_y") ? (float)atof(spawnSection.get(prefix + "vel_y").c_str()) : 0.0f;
	float velZ = spawnSection.has(prefix + "vel_z") ? (float)atof(spawnSection.get(prefix + "vel_z").c_str()) : 0.0f;

	if (type != "vehicle" && type != "ped")
	{
		// WR-06: any entity spawned by an earlier call to
		// SpawnScenarioEntity() in this same [spawn] loop (see the caller
		// in HeadlessTestLoop) is already `new`'d and added to CWorld at
		// this point, and is NOT removed/deleted here. Harmless today
		// because exit(1) tears down the whole process immediately - the
		// OS reclaims everything. This assumption would need real cleanup
		// (CWorld::Remove + delete) if this function is ever reused across
		// multiple scenario runs in one process (e.g. a future
		// --headless-batch mode).
		printf("HeadlessTestLoop: '%s' entity%d_type must be 'vehicle' or 'ped' (got '%s'), aborting.\n",
			scenarioPath, index, type.c_str());
		exit(1);
	}

	CPhysical *entity = nil;

	if (type == "vehicle")
	{
		int32 modelId = ResolveModelId(modelStr);
		if (!ValidateModelId(modelId) || CModelInfo::GetModelInfo(modelId)->GetModelType() != MITYPE_VEHICLE)
		{
			// WR-06: same "already-spawned entities from a prior loop
			// iteration are not cleaned up" assumption as above - see the
			// comment on the entity_type check. Harmless while exit(1)
			// tears down the whole process.
			printf("HeadlessTestLoop: '%s' entity%d_model '%s' is not a valid loaded vehicle model, aborting.\n",
				scenarioPath, index, modelStr.c_str());
			exit(1);
		}

		if (CModelInfo::IsBikeModel(modelId))
			entity = new CBike(modelId, MISSION_VEHICLE);
		else if (CModelInfo::IsBoatModel(modelId))
			entity = new CBoat(modelId, MISSION_VEHICLE);
		else if (CModelInfo::IsHeliModel(modelId))
			entity = new CHeli(modelId, MISSION_VEHICLE);
		else
			entity = new CAutomobile(modelId, MISSION_VEHICLE);
	}
	else // type == "ped"
	{
		CPed *ped = new CPed(PEDTYPE_CIVMALE);
		if (!modelStr.empty())
		{
			int32 modelId = ResolveModelId(modelStr);
			if (!ValidateModelId(modelId) || !IsPedModel((int16)modelId))
			{
				// WR-06: same "already-spawned entities from a prior loop
				// iteration are not cleaned up" assumption as above - see
				// the comment on the entity_type check. Harmless while
				// exit(1) tears down the whole process.
				printf("HeadlessTestLoop: '%s' entity%d_model '%s' is not a valid loaded ped model, aborting.\n",
					scenarioPath, index, modelStr.c_str());
				exit(1);
			}
			ped->SetModelIndex((uint32)modelId);
		}
		entity = ped;
	}

	entity->SetPosition(posX, posY, posZ);
	entity->SetHeading(DEGTORAD(heading));
	entity->SetStatus(STATUS_PHYSICS);
	entity->SetMoveSpeed(velX, velY, velZ);
	CWorld::Add(entity);

	return entity;
}

// track_player / [spawn] booleans (e.g. "track_player=false") - anything
// other than "false"/"0"/"no" is treated as true, matching the tolerant
// parsing style already used for numeric fields in this file.
bool ParseBoolField(const mINI::INIMap<std::string> &section, const char *key, bool defaultValue)
{
	if (!section.has(key))
		return defaultValue;
	std::string value = section.get(key);
	return !(value == "false" || value == "0" || value == "no");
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

	// Whether to keep tracking the pre-existing player ped (entityId 0) -
	// scenarios that only exercise spawned entities (e.g. a vehicle-vehicle
	// collision) can opt out via track_player=false.
	bool trackPlayer = ParseBoolField(section, "track_player", true);

	// Optional initial reposition of the player ped, e.g. so a spawned
	// vehicle's scripted trajectory actually intersects it
	// (collision_ped_veh). Only applied when the full x/y/z triple is given
	// together - a partial override would silently leave the player in an
	// inconsistent position.
	if (section.has("player_pos_x") && section.has("player_pos_y") && section.has("player_pos_z"))
	{
		float playerPosX = (float)atof(section.get("player_pos_x").c_str());
		float playerPosY = (float)atof(section.get("player_pos_y").c_str());
		float playerPosZ = (float)atof(section.get("player_pos_z").c_str());
		CPlayerPed *playerToPosition = FindPlayerPed();
		if (playerToPosition != nil)
			playerToPosition->SetPosition(playerPosX, playerPosY, playerPosZ);
	}
	if (section.has("player_heading"))
	{
		float playerHeading = (float)atof(section.get("player_heading").c_str());
		CPlayerPed *playerToPosition = FindPlayerPed();
		if (playerToPosition != nil)
			playerToPosition->SetHeading(DEGTORAD(playerHeading));
	}

	// Build the list of entities sampled into the trace every tick: the
	// player ped (entityId 0, unless track_player=false) followed by each
	// [spawn]-declared entity (entityId 1..N, in .ini order).
	std::vector<TrackedEntity> trackedEntities;
	trackedEntities.reserve(1 + kHeadlessMaxSpawnedEntities);

	if (trackPlayer)
	{
		CPlayerPed *player = FindPlayerPed();
		trackedEntities.push_back({ (CPhysical *)player, 0 });
	}

	mINI::INIMap<std::string> spawnSection = scenarioCfg.get("spawn");
	uint32_t nextEntityId = 1;
	for (int32 spawnIndex = 1; spawnIndex <= kHeadlessMaxSpawnedEntities; spawnIndex++)
	{
		if (!spawnSection.has("entity" + std::to_string(spawnIndex) + "_type"))
			break;

		CPhysical *spawned = SpawnScenarioEntity(spawnSection, spawnIndex, gHeadlessScenarioPath);
		trackedEntities.push_back({ spawned, nextEntityId });
		nextEntityId++;
	}

	if (trackedEntities.empty())
	{
		printf("HeadlessTestLoop: scenario '%s' tracks zero entities (track_player=false and no [spawn] entities), aborting.\n",
			gHeadlessScenarioPath);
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

	TraceFileHeader header = { { 'R', 'V', 'C', 'T' }, 1, (uint32_t)trackedEntities.size(), (uint32_t)ticks };
	fwrite(&header, sizeof(header), 1, traceFile);

	// Under FIXED_TIMESTEP_SIM, `ticks` means "target count of logical ticks
	// to execute", not "outer loop iterations" - CTimer::Update() runs once
	// per outer (simulated render-frame) iteration, and CGame::Process() +
	// sampling run once per logical tick actually drained from the
	// accumulator (0 or more per outer iteration), mirroring Idle()'s
	// semantics (see 03-RESEARCH.md Pitfall 2). Each outer iteration
	// advances frameTimeLogical by gHeadlessForcedFrameTimeMs > 0
	// (guaranteed by the fps>0.0f check above), so the while always
	// converges.
	int32 ticksExecuted = 0;
	while (ticksExecuted < ticks)
	{
		CTimer::Update();

		// Sample input once per OUTER (render-cadence) iteration, before any of this
		// iteration's ticks run - not once per tick. This mirrors the live path
		// (main.cpp Idle(): CPad::UpdatePads() runs once, before the tick for-loop,
		// so all N ticks in that frame share one sampled pad state - real hardware
		// is only polled once per Idle() call, never once per tick). Sampling per
		// tick (as this loop previously did) is invisible at fps>=30 (<=1 tick/frame
		// almost always) but diverges from the live cadence whenever more than one
		// tick runs per iteration - exactly FID-03's 20/15fps regime - which would
		// silently falsify the harness as an oracle for that scenario. Found by
		// gsd-integration-checker during the v1.0 milestone audit.
		if (!scriptedInputs.empty())
		{
			size_t idx = (size_t)ticksExecuted < scriptedInputs.size() ? (size_t)ticksExecuted : scriptedInputs.size() - 1;
			gHeadlessCurrentInput = scriptedInputs[idx];
		}
		else
		{
			gHeadlessCurrentInput = CControllerState();
		}

		CPad::UpdatePads();

#ifdef FIXED_TIMESTEP_SIM
		uint32 ticksThisIteration = CTimer::GetLogicalFramesPassed();
		for (uint32 t = 0; t < ticksThisIteration && ticksExecuted < ticks; t++)
		{
			CGame::Process();
			CTimer::SetFrameCounter(CTimer::GetFrameCounter() + 1);

			// Sample every tracked entity (player and/or [spawn]-declared) once
			// per logical tick actually executed, in trackedEntities order -
			// both the 30fps and 144fps runs of the same scenario cover the
			// same amount of simulated time and produce the same tickCount,
			// so the resulting record layout is comparable index-for-index by
			// fidelity-compare (02-03).
			for (size_t i = 0; i < trackedEntities.size(); i++)
			{
				CPhysical *entity = trackedEntities[i].physical;

				TraceRecord record;
				memset(&record, 0, sizeof(record));
				record.tick = (uint32_t)ticksExecuted;
				record.entityId = trackedEntities[i].entityId;

				if (entity != nil)
				{
					const CVector &pos = entity->GetPosition();
					const CVector &right = entity->GetRight();
					const CVector &forward = entity->GetForward();
					const CVector &up = entity->GetUp();
					const CVector &moveSpeed = entity->GetMoveSpeed();
					const CVector &turnSpeed = entity->GetTurnSpeed();

					record.position[0] = pos.x; record.position[1] = pos.y; record.position[2] = pos.z;
					record.right[0] = right.x; record.right[1] = right.y; record.right[2] = right.z;
					record.forward[0] = forward.x; record.forward[1] = forward.y; record.forward[2] = forward.z;
					record.up[0] = up.x; record.up[1] = up.y; record.up[2] = up.z;
					record.moveSpeed[0] = moveSpeed.x; record.moveSpeed[1] = moveSpeed.y; record.moveSpeed[2] = moveSpeed.z;
					record.turnSpeed[0] = turnSpeed.x; record.turnSpeed[1] = turnSpeed.y; record.turnSpeed[2] = turnSpeed.z;
				}

				fwrite(&record, sizeof(record), 1, traceFile);
			}

			ticksExecuted++;
		}
#else
		CGame::Process();

		for (size_t i = 0; i < trackedEntities.size(); i++)
		{
			CPhysical *entity = trackedEntities[i].physical;

			TraceRecord record;
			memset(&record, 0, sizeof(record));
			record.tick = (uint32_t)ticksExecuted;
			record.entityId = trackedEntities[i].entityId;

			if (entity != nil)
			{
				const CVector &pos = entity->GetPosition();
				const CVector &right = entity->GetRight();
				const CVector &forward = entity->GetForward();
				const CVector &up = entity->GetUp();
				const CVector &moveSpeed = entity->GetMoveSpeed();
				const CVector &turnSpeed = entity->GetTurnSpeed();

				record.position[0] = pos.x; record.position[1] = pos.y; record.position[2] = pos.z;
				record.right[0] = right.x; record.right[1] = right.y; record.right[2] = right.z;
				record.forward[0] = forward.x; record.forward[1] = forward.y; record.forward[2] = forward.z;
				record.up[0] = up.x; record.up[1] = up.y; record.up[2] = up.z;
				record.moveSpeed[0] = moveSpeed.x; record.moveSpeed[1] = moveSpeed.y; record.moveSpeed[2] = moveSpeed.z;
				record.turnSpeed[0] = turnSpeed.x; record.turnSpeed[1] = turnSpeed.y; record.turnSpeed[2] = turnSpeed.z;
			}

			fwrite(&record, sizeof(record), 1, traceFile);
		}

		ticksExecuted++;
#endif

		// LAT-03 / Pitfall 1 (04-RESEARCH.md): HeadlessTestLoop() never passes
		// through Idle(), so it mirrors the camera call site moved there by
		// this plan's Task 1 - once per outer (render-cadence) iteration,
		// after all logical ticks of that iteration, never once per tick.
		// Without this, CCarCtrl::GenerateRandomCars() (runs every tick under
		// headless) reads a camera frozen at its initial state, diverging the
		// RNG sequence and changing the VAL-06 traces even though physics
		// itself is unchanged. Same two guards as the live path (Task 1);
		// deterministic because CTimer::GetTimeStepRender() derives from
		// gHeadlessForcedFrameTimeMs under gbHeadlessTest.
		if (!CTimer::GetIsPaused() && CReplay::ShouldStandardCameraBeProcessed())
			TheCamera.Process();
	}

	fclose(traceFile);

	RsGlobal.quit = TRUE;
}
