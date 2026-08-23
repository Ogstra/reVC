#pragma once

// Shared binary trace format for the Phase 2 fidelity harness.
//
// This header is intentionally engine-free: it must compile standalone,
// with no dependency on any reVC engine type (CVector, CMatrix, etc.) or
// platform header, because it is included both by the in-engine headless
// harness (src/core/HeadlessTest.cpp) and, from Phase 02-03 onward, by the
// standalone `fidelity-compare` tool which does not link against the
// engine or librw. Do not add engine includes here.

#include <cstdint>

#pragma pack(push, 1)

struct TraceFileHeader
{
	char magic[4];       // {'R', 'V', 'C', 'T'}
	uint32_t version;    // 1
	uint32_t entityCount;
	uint32_t tickCount;
};

struct TraceRecord
{
	uint32_t tick;
	uint32_t entityId;
	float position[3];
	float right[3];
	float forward[3];
	float up[3];
	float moveSpeed[3];
	float turnSpeed[3];
};

#pragma pack(pop)

static_assert(sizeof(TraceRecord) == 80, "TraceRecord layout changed - bump trace format version");
