// fidelity-compare - standalone comparator for the Phase 2 fidelity harness.
//
// Reads two binary trace files produced by the in-engine headless harness
// (src/core/HeadlessTest.cpp, format defined in tools/trace_format.h) and
// reports, per field (position, orientation, moveSpeed, turnSpeed), the
// maximum and cumulative divergence across all ticks. Exit code is 0 when
// every field's maximum divergence is within its configured tolerance, and
// non-zero otherwise.
//
// This tool is intentionally standalone: it does not include or link
// against any reVC engine or librw header (no CVector, CMatrix, Timer.h,
// Pad.h, windows.h, glfw, ...). It only depends on the C++ standard library,
// the shared engine-free trace_format.h, and the already-vendored
// header-only mINI parser (src/extras/ini.h) for reading a scenario file's
// [tolerance] section - the same mechanism HeadlessTest.cpp uses to read
// [scenario].
//
// Tolerance is configured per-scenario via `--tolerance <scenario.ini>`,
// which reads keys `tolerance_pos` / `tolerance_vel` / `tolerance_rot` from
// the `[tolerance]` section of that file (see scenarios/tracer_smoke.ini).
// This is the PRIMARY mechanism, per CONTEXT.md's explicit decision that
// tolerance must not be a hardcoded global. `--tolerance-pos/vel/rot` CLI
// flags are an optional override on top of (or instead of) a scenario file.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>

#include "trace_format.h"

#define MINI_CASE_SENSITIVE
#include "ini.h"

// ---------------------------------------------------------------------
// Default tolerances (T-02-08: never a magic number inline - named
// constants, documented in --help, used only when no --tolerance file
// and no override flags are given).
// ---------------------------------------------------------------------
static const float kDefaultTolerancePos = 0.05f; // meters
static const float kDefaultToleranceVel = 0.05f; // units/tick
static const float kDefaultToleranceRot = 0.01f; // dimensionless (1 - dot)

struct Tolerance
{
	float pos = kDefaultTolerancePos;
	float vel = kDefaultToleranceVel;
	float rot = kDefaultToleranceRot;
};

struct FieldDivergence
{
	double max = 0.0;
	double cumulative = 0.0;

	void observe(double value)
	{
		if (value > max)
			max = value;
		cumulative += value;
	}
};

struct CompareReport
{
	FieldDivergence position;
	FieldDivergence orientation;
	FieldDivergence moveSpeed;
	FieldDivergence turnSpeed;
	uint32_t recordsCompared = 0;
};

// ---------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------
static float Vec3Distance(const float a[3], const float b[3])
{
	float dx = a[0] - b[0];
	float dy = a[1] - b[1];
	float dz = a[2] - b[2];
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

static float Vec3Dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Angular divergence between two orthonormal bases: 0 when identical,
// growing with the angle between the corresponding axes. Uses
// (1 - dot(axisA, axisB)) summed across right/forward/up, which is 0 for
// identical bases and grows smoothly as the bases diverge.
static float BasisDivergence(const TraceRecord& a, const TraceRecord& b)
{
	float dRight = 1.0f - Vec3Dot(a.right, b.right);
	float dForward = 1.0f - Vec3Dot(a.forward, b.forward);
	float dUp = 1.0f - Vec3Dot(a.up, b.up);
	return dRight + dForward + dUp;
}

// ---------------------------------------------------------------------
// Core comparison logic - operates purely on in-memory buffers, shared by
// both the real file-reading path and --self-test, per the plan's
// instruction to refactor comparison out of file/tolerance reading.
// ---------------------------------------------------------------------
static CompareReport CompareRecords(const TraceRecord* a, const TraceRecord* b, uint32_t count)
{
	CompareReport report;
	report.recordsCompared = count;
	for (uint32_t i = 0; i < count; i++)
	{
		report.position.observe(Vec3Distance(a[i].position, b[i].position));
		report.orientation.observe(BasisDivergence(a[i], b[i]));
		report.moveSpeed.observe(Vec3Distance(a[i].moveSpeed, b[i].moveSpeed));
		report.turnSpeed.observe(Vec3Distance(a[i].turnSpeed, b[i].turnSpeed));
	}
	return report;
}

// WR-03: verify both traces' records are actually aligned by tick/entityId
// before diffing them purely by array index. Two traces with equal
// entityCount/tickCount but records in a different order (e.g. a different
// [spawn] section order, or a future harness change that reorders tracked
// entities) would otherwise be silently diffed record-for-record against
// unrelated entities/ticks, producing a false PASS or a misleading FAIL.
static bool ValidateRecordAlignment(const TraceRecord* a, const TraceRecord* b, uint32_t count,
                                     const std::string& pathA, const std::string& pathB)
{
	for (uint32_t i = 0; i < count; i++)
	{
		if (a[i].tick != b[i].tick || a[i].entityId != b[i].entityId)
		{
			std::fprintf(stderr,
			             "error: record %u misaligned between '%s' and '%s' (A: tick=%u entity=%u, B: tick=%u entity=%u)\n",
			             i, pathA.c_str(), pathB.c_str(), a[i].tick, a[i].entityId, b[i].tick, b[i].entityId);
			return false;
		}
	}
	return true;
}

static bool ReportWithinTolerance(const CompareReport& report, const Tolerance& tol)
{
	return report.position.max <= tol.pos &&
	       report.moveSpeed.max <= tol.vel &&
	       report.turnSpeed.max <= tol.vel &&
	       report.orientation.max <= tol.rot;
}

static void PrintReport(const CompareReport& report, const Tolerance& tol, FILE* out)
{
	std::fprintf(out, "records compared: %u\n", report.recordsCompared);
	std::fprintf(out, "position:    max=%.6f acumulada=%.6f (tolerancia=%.6f)\n",
	             report.position.max, report.position.cumulative, tol.pos);
	std::fprintf(out, "orientation: max=%.6f acumulada=%.6f (tolerancia=%.6f)\n",
	             report.orientation.max, report.orientation.cumulative, tol.rot);
	std::fprintf(out, "moveSpeed:   max=%.6f acumulada=%.6f (tolerancia=%.6f)\n",
	             report.moveSpeed.max, report.moveSpeed.cumulative, tol.vel);
	std::fprintf(out, "turnSpeed:   max=%.6f acumulada=%.6f (tolerancia=%.6f)\n",
	             report.turnSpeed.max, report.turnSpeed.cumulative, tol.vel);
}

// ---------------------------------------------------------------------
// Tolerance loading (T-02-08: negative/non-numeric values fall back to
// the default with a stderr warning rather than undefined behaviour).
// ---------------------------------------------------------------------
static float ParseNonNegativeFloat(const std::string& value, float fallback, const char* fieldName)
{
	if (value.empty())
		return fallback;
	char* endPtr = nullptr;
	float parsed = std::strtof(value.c_str(), &endPtr);
	if (endPtr == value.c_str() || parsed < 0.0f)
	{
		std::fprintf(stderr, "warning: invalid %s '%s', using default %.6f\n", fieldName, value.c_str(), fallback);
		return fallback;
	}
	return parsed;
}

static bool LoadToleranceFromFile(const std::string& path, Tolerance& tol)
{
	mINI::INIFile ini(path);
	mINI::INIStructure cfg;
	if (!ini.read(cfg))
	{
		std::fprintf(stderr, "error: could not read tolerance file '%s'\n", path.c_str());
		return false;
	}
	mINI::INIMap<std::string> section = cfg.get("tolerance");
	if (section.has("tolerance_pos"))
		tol.pos = ParseNonNegativeFloat(section.get("tolerance_pos"), kDefaultTolerancePos, "tolerance_pos");
	if (section.has("tolerance_vel"))
		tol.vel = ParseNonNegativeFloat(section.get("tolerance_vel"), kDefaultToleranceVel, "tolerance_vel");
	if (section.has("tolerance_rot"))
		tol.rot = ParseNonNegativeFloat(section.get("tolerance_rot"), kDefaultToleranceRot, "tolerance_rot");
	return true;
}

// ---------------------------------------------------------------------
// File reading (T-02-07: validate magic/version and exact file size
// before any record fread - never read past the shorter file).
// ---------------------------------------------------------------------
struct TraceFile
{
	TraceFileHeader header{};
	std::vector<TraceRecord> records;
};

static bool ReadTraceFile(const std::string& path, TraceFile& out)
{
	FILE* f = std::fopen(path.c_str(), "rb");
	if (!f)
	{
		std::fprintf(stderr, "error: could not open trace file '%s'\n", path.c_str());
		return false;
	}

	if (std::fread(&out.header, sizeof(TraceFileHeader), 1, f) != 1)
	{
		std::fprintf(stderr, "error: '%s' is too small to contain a TraceFileHeader\n", path.c_str());
		std::fclose(f);
		return false;
	}

	if (std::memcmp(out.header.magic, "RVCT", 4) != 0 || out.header.version != 1)
	{
		std::fprintf(stderr, "error: '%s' has an invalid/unsupported trace header (magic/version mismatch)\n", path.c_str());
		std::fclose(f);
		return false;
	}

	// Validate the file's actual size matches the header's declared record
	// count exactly, before reading any records (T-02-07: truncated/corrupt
	// files must never be read past their real size).
	long headerEnd = std::ftell(f);
	if (std::fseek(f, 0, SEEK_END) != 0)
	{
		std::fprintf(stderr, "error: could not seek '%s'\n", path.c_str());
		std::fclose(f);
		return false;
	}
	long fileSize = std::ftell(f);
	std::fseek(f, headerEnd, SEEK_SET);

	// WR-02: tickCount/entityCount are read directly from a possibly
	// corrupt/crafted file header. Multiplying them together and then by
	// sizeof(TraceRecord) can overflow a 64-bit integer and wrap around to
	// a small value that coincidentally matches a truncated file's real
	// size - defeating the truncation/corruption check below and reaching
	// resize() with an astronomically large count, which throws instead of
	// producing the intended clean error message. Bound the declared
	// record count to a generous-but-sane maximum before doing arithmetic
	// with it.
	static const uint64_t kMaxRecords = 10000000; // generous upper bound
	uint64_t tickCount64 = static_cast<uint64_t>(out.header.tickCount);
	uint64_t entityCount64 = static_cast<uint64_t>(out.header.entityCount);
	if (tickCount64 != 0 && entityCount64 > kMaxRecords / tickCount64)
	{
		std::fprintf(stderr, "error: '%s' declares an unreasonable record count (tickCount=%llu entityCount=%llu)\n",
		             path.c_str(), static_cast<unsigned long long>(tickCount64), static_cast<unsigned long long>(entityCount64));
		std::fclose(f);
		return false;
	}

	uint64_t expectedRecords = tickCount64 * entityCount64;
	uint64_t expectedSize = static_cast<uint64_t>(sizeof(TraceFileHeader)) + expectedRecords * static_cast<uint64_t>(sizeof(TraceRecord));
	if (static_cast<uint64_t>(fileSize) != expectedSize)
	{
		std::fprintf(stderr, "error: '%s' is truncated/corrupt - expected %llu bytes, found %ld\n",
		             path.c_str(), static_cast<unsigned long long>(expectedSize), fileSize);
		std::fclose(f);
		return false;
	}

	out.records.resize(static_cast<size_t>(expectedRecords));
	if (expectedRecords > 0 &&
	    std::fread(out.records.data(), sizeof(TraceRecord), static_cast<size_t>(expectedRecords), f) != expectedRecords)
	{
		std::fprintf(stderr, "error: failed to read all records from '%s'\n", path.c_str());
		std::fclose(f);
		return false;
	}

	std::fclose(f);
	return true;
}

// ---------------------------------------------------------------------
// --self-test: fabricates in-memory trace pairs (plus a temporary .ini
// with a [tolerance] section) and runs them through the same
// CompareRecords()/ReportWithinTolerance() functions used for real files,
// so the exit-code contract and file-based tolerance parsing are both
// exercised without needing real trace data or GTA:VC assets.
// ---------------------------------------------------------------------
static TraceRecord MakeBaseRecord(uint32_t tick, uint32_t entityId)
{
	TraceRecord r{};
	r.tick = tick;
	r.entityId = entityId;
	r.position[0] = 100.0f; r.position[1] = 200.0f; r.position[2] = 10.0f;
	r.right[0] = 1.0f; r.right[1] = 0.0f; r.right[2] = 0.0f;
	r.forward[0] = 0.0f; r.forward[1] = 1.0f; r.forward[2] = 0.0f;
	r.up[0] = 0.0f; r.up[1] = 0.0f; r.up[2] = 1.0f;
	r.moveSpeed[0] = 0.1f; r.moveSpeed[1] = 0.2f; r.moveSpeed[2] = 0.0f;
	r.turnSpeed[0] = 0.0f; r.turnSpeed[1] = 0.0f; r.turnSpeed[2] = 0.01f;
	return r;
}

static bool WriteTempToleranceFile(const std::string& path)
{
	FILE* f = std::fopen(path.c_str(), "wb");
	if (!f)
		return false;
	std::fputs("[tolerance]\ntolerance_pos=0.01\ntolerance_vel=0.05\ntolerance_rot=0.01\n", f);
	std::fclose(f);
	return true;
}

static int RunSelfTest()
{
	int failures = 0;
	std::string tmpIniPath = "fidelity-compare-selftest-tolerance.ini";
	if (!WriteTempToleranceFile(tmpIniPath))
	{
		std::fprintf(stderr, "self-test error: could not write temporary tolerance file\n");
		return 1;
	}

	Tolerance tol;
	if (!LoadToleranceFromFile(tmpIniPath, tol))
	{
		std::fprintf(stderr, "self-test error: could not load temporary tolerance file\n");
		std::remove(tmpIniPath.c_str());
		return 1;
	}

	// Test 1: identical records -> divergence 0 in all fields -> within tolerance.
	{
		TraceRecord a = MakeBaseRecord(0, 0);
		TraceRecord b = MakeBaseRecord(0, 0);
		CompareReport report = CompareRecords(&a, &b, 1);
		bool within = ReportWithinTolerance(report, tol);
		bool zeroDivergence = report.position.max == 0.0 && report.orientation.max == 0.0 &&
		                       report.moveSpeed.max == 0.0 && report.turnSpeed.max == 0.0;
		bool pass = within && zeroDivergence;
		std::printf("[self-test] Test 1 (identical records, within tolerance): %s\n", pass ? "PASS" : "FAIL");
		if (!pass)
			failures++;
	}

	// Test 2: small divergence (0.001) within tolerance_pos=0.01 -> within tolerance.
	{
		TraceRecord a = MakeBaseRecord(0, 0);
		TraceRecord b = MakeBaseRecord(0, 0);
		b.position[0] += 0.001f;
		CompareReport report = CompareRecords(&a, &b, 1);
		bool within = ReportWithinTolerance(report, tol);
		bool pass = within && report.position.max > 0.0 && report.position.max < tol.pos;
		std::printf("[self-test] Test 2 (small divergence, within tolerance): %s\n", pass ? "PASS" : "FAIL");
		if (!pass)
			failures++;
	}

	// Test 3: large divergence (0.5) exceeds tolerance_pos=0.01 -> outside tolerance, detected correctly.
	{
		TraceRecord a = MakeBaseRecord(0, 0);
		TraceRecord b = MakeBaseRecord(0, 0);
		b.position[0] += 0.5f;
		CompareReport report = CompareRecords(&a, &b, 1);
		bool within = ReportWithinTolerance(report, tol);
		bool pass = !within && report.position.max > tol.pos;
		std::printf("[self-test] Test 3 (large divergence, outside tolerance detected): %s\n", pass ? "PASS" : "FAIL");
		if (!pass)
			failures++;
	}

	std::remove(tmpIniPath.c_str());

	if (failures == 0)
	{
		std::printf("[self-test] ALL PASS\n");
		return 0;
	}
	std::printf("[self-test] %d case(s) FAILED\n", failures);
	return 1;
}

// ---------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------
static void PrintHelp(const char* argv0)
{
	std::printf(
		"Usage: %s <traceA> <traceB> --tolerance <scenario.ini> [--tolerance-pos N] [--tolerance-vel N] [--tolerance-rot N]\n"
		"       %s --self-test\n"
		"\n"
		"Compares two binary trace files (see tools/trace_format.h) and reports the\n"
		"maximum and cumulative divergence per field (position, orientation,\n"
		"moveSpeed, turnSpeed). Exit code 0 when all fields are within tolerance,\n"
		"non-zero otherwise.\n"
		"\n"
		"  --tolerance <path>     Read tolerance from the [tolerance] section of a\n"
		"                         scenario .ini file (tolerance_pos/tolerance_vel/\n"
		"                         tolerance_rot). Primary mechanism.\n"
		"  --tolerance-pos <N>    Override position tolerance (meters).\n"
		"  --tolerance-vel <N>    Override moveSpeed/turnSpeed tolerance (units/tick).\n"
		"  --tolerance-rot <N>    Override orientation tolerance (dimensionless).\n"
		"  --self-test            Run internal synthetic self-checks, no files needed.\n"
		"\n"
		"Defaults when neither --tolerance nor overrides are given:\n"
		"  tolerance_pos=%.6f tolerance_vel=%.6f tolerance_rot=%.6f\n",
		argv0, argv0, kDefaultTolerancePos, kDefaultToleranceVel, kDefaultToleranceRot);
}

int main(int argc, char** argv)
{
	if (argc >= 2 && std::strcmp(argv[1], "--self-test") == 0)
		return RunSelfTest();

	if (argc >= 2 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0))
	{
		PrintHelp(argv[0]);
		return 0;
	}

	if (argc < 3)
	{
		PrintHelp(argv[0]);
		return 2;
	}

	std::string pathA = argv[1];
	std::string pathB = argv[2];
	Tolerance tol;
	bool haveOverridePos = false, haveOverrideVel = false, haveOverrideRot = false;

	for (int i = 3; i < argc; i++)
	{
		std::string arg = argv[i];
		if (arg == "--tolerance" && i + 1 < argc)
		{
			if (!LoadToleranceFromFile(argv[++i], tol))
				return 2;
		}
		else if (arg == "--tolerance-pos" && i + 1 < argc)
		{
			tol.pos = ParseNonNegativeFloat(argv[++i], kDefaultTolerancePos, "tolerance-pos");
			haveOverridePos = true;
		}
		else if (arg == "--tolerance-vel" && i + 1 < argc)
		{
			tol.vel = ParseNonNegativeFloat(argv[++i], kDefaultToleranceVel, "tolerance-vel");
			haveOverrideVel = true;
		}
		else if (arg == "--tolerance-rot" && i + 1 < argc)
		{
			tol.rot = ParseNonNegativeFloat(argv[++i], kDefaultToleranceRot, "tolerance-rot");
			haveOverrideRot = true;
		}
		else
		{
			std::fprintf(stderr, "warning: unrecognized argument '%s'\n", arg.c_str());
		}
	}
	(void)haveOverridePos; (void)haveOverrideVel; (void)haveOverrideRot;

	TraceFile fileA, fileB;
	if (!ReadTraceFile(pathA, fileA))
		return 2;
	if (!ReadTraceFile(pathB, fileB))
		return 2;

	if (fileA.header.entityCount != fileB.header.entityCount ||
	    fileA.header.tickCount != fileB.header.tickCount)
	{
		std::fprintf(stderr,
		             "error: incompatible trace headers - A(entityCount=%u tickCount=%u) vs B(entityCount=%u tickCount=%u)\n",
		             fileA.header.entityCount, fileA.header.tickCount,
		             fileB.header.entityCount, fileB.header.tickCount);
		return 2;
	}

	uint32_t count = static_cast<uint32_t>(fileA.records.size());
	if (!ValidateRecordAlignment(fileA.records.data(), fileB.records.data(), count, pathA, pathB))
		return 2;
	CompareReport report = CompareRecords(fileA.records.data(), fileB.records.data(), count);
	PrintReport(report, tol, stdout);

	bool within = ReportWithinTolerance(report, tol);
	if (!within)
	{
		std::fprintf(stderr, "FAIL: divergence exceeds tolerance\n");
		return 1;
	}

	std::printf("PASS: within tolerance\n");
	return 0;
}
