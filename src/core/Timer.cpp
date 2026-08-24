#define WITHWINDOWS
#include "common.h"
#include "crossplatform.h"

#include "DMAudio.h"
#include "Record.h"
#include "Timer.h"
#include "SpecialFX.h"
#include "main.h"
#include "HeadlessTest.h"
#include "PlatformTime.h"

uint32 CTimer::m_snTimeInMilliseconds;
uint32 CTimer::m_snTimeInMillisecondsPauseMode = 1;

uint32 CTimer::m_snTimeInMillisecondsNonClipped;
uint32 CTimer::m_snPreviousTimeInMilliseconds;
uint32 CTimer::m_FrameCounter;
float CTimer::ms_fTimeScale;
float CTimer::ms_fTimeStep;
float CTimer::ms_fTimeStepNonClipped;
#ifdef FIXED_TIMESTEP_SIM
float CTimer::ms_fTimeStepRender;
float CTimer::ms_fTimeStepRenderNonClipped;
#endif
bool  CTimer::m_UserPause;
bool  CTimer::m_CodePause; 
#ifdef FIX_BUGS
uint32 CTimer::m_LogicalFrameCounter;
uint32 CTimer::m_LogicalFramesPassed;
double CTimer::ms_dFrameTimeLogicalResidual;
#endif

static double g_oldPlatformTimeMs = 0.0;
static double g_suspendPlatformTimeMs = 0.0;

uint32 suspendDepth;

#ifdef FIXED_TIMESTEP_SIM
// Hard cap on logical ticks drained per CTimer::Update() call. A streaming/GC hitch
// beyond kMaxTicksPerFrame * (1000.0/30.0) ~= 166ms of simulated time is discarded,
// not accumulated for later frames — see SIM-03 / 03-RESEARCH.md Pattern 2.
static const uint32 kMaxTicksPerFrame = 5;
#endif

void CTimer::Initialise(void)
{
	debug("Initialising CTimer...\n");
	
	ms_fTimeScale = 1.0f;
	ms_fTimeStep = 1.0f;
	suspendDepth = 0;
	m_UserPause = false;
	m_CodePause = false;
	m_snTimeInMillisecondsNonClipped = 0;
	m_snPreviousTimeInMilliseconds = 0;
	m_snTimeInMilliseconds = 1;
#ifdef FIX_BUGS
	m_LogicalFrameCounter = 0;
	m_LogicalFramesPassed = 0;
#endif
	
	g_oldPlatformTimeMs = PlatformTime_GetMs();

	m_snTimeInMilliseconds = m_snPreviousTimeInMilliseconds;
	
	m_FrameCounter = 0;
	
	DMAudio.ResetTimers(m_snPreviousTimeInMilliseconds);
	
	debug("CTimer ready\n");
}

void CTimer::Shutdown(void)
{
	;
}

#ifdef FIX_BUGS
void CTimer::Update(void)
{ 
	static double frameTimeFraction = 0.0;
	static double frameTimeFractionScaled = 0.0;
	double frameTime;
	double dblUpdInMs;

	m_snPreviousTimeInMilliseconds = m_snTimeInMilliseconds;

	if (gbHeadlessTest) {
		dblUpdInMs = gHeadlessForcedFrameTimeMs;
		frameTime = dblUpdInMs * ms_fTimeScale;
	} else
	{
		double nowMs = PlatformTime_GetMs();

		double updInMs = nowMs - g_oldPlatformTimeMs;

		g_oldPlatformTimeMs = nowMs;

		double updInMsScaled = GetIsPaused() ? updInMs : updInMs * ms_fTimeScale;

		frameTime = updInMsScaled;

		dblUpdInMs = updInMs;
	}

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

	frameTimeFraction += dblUpdInMs;
	frameTimeFractionScaled += frameTime;

	m_snTimeInMillisecondsPauseMode += uint32(frameTimeFraction);

	if ( GetIsPaused() )
		ms_fTimeStep = 0.0f;
	else
	{
		m_snTimeInMilliseconds += uint32(frameTimeFractionScaled);
		m_snTimeInMillisecondsNonClipped += uint32(frameTimeFractionScaled);
		ms_fTimeStep = frameTime / 1000.0f * 50.0f;
	}
#ifdef FIXED_TIMESTEP_SIM
	SetTimeStepRender(GetIsPaused() ? 0.0f : (frameTime / 1000.0f * 50.0f));
	if (!GetIsPaused())
		SetTimeStep(GetDefaultTimeStep()); // force the 30 FPS-equivalent dt during simulation (SIM-05)
#endif
	frameTimeFraction -= uint32(frameTimeFraction);
	frameTimeFractionScaled -= uint32(frameTimeFractionScaled);

	if ( ms_fTimeStep < 0.01f && !GetIsPaused() && !CSpecialFX::bSnapShotActive)
		ms_fTimeStep = 0.01f;
#ifdef FIXED_TIMESTEP_SIM
	if ( ms_fTimeStepRender < 0.01f && !GetIsPaused() && !CSpecialFX::bSnapShotActive)
		SetTimeStepRender(0.01f);
#endif

	ms_fTimeStepNonClipped = ms_fTimeStep;
#ifdef FIXED_TIMESTEP_SIM
	ms_fTimeStepRenderNonClipped = ms_fTimeStepRender;
#endif

	if ( !CRecordDataForGame::IsPlayingBack() )
	{
		ms_fTimeStep = Min(3.0f, ms_fTimeStep);
#ifdef FIXED_TIMESTEP_SIM
		SetTimeStepRender(Min(3.0f, GetTimeStepRender()));
#endif

		if ( (m_snTimeInMilliseconds - m_snPreviousTimeInMilliseconds) > 60 )
			m_snTimeInMilliseconds = m_snPreviousTimeInMilliseconds + 60;
	}

	if ( CRecordDataForChase::IsRecording() )
	{
		ms_fTimeStep = 1.0f;
		m_snTimeInMilliseconds = m_snPreviousTimeInMilliseconds + 16;
#ifdef FIXED_TIMESTEP_SIM
		SetTimeStepRender(1.0f);
#endif
	}

#ifndef FIXED_TIMESTEP_SIM
	// With fixed ticks, Idle() and HeadlessTestLoop() increment this once per CGame::Process().
	m_FrameCounter++;
#endif
}
#else
void CTimer::Update(void)
{
	m_snPreviousTimeInMilliseconds = m_snTimeInMilliseconds;

	if (gbHeadlessTest)
	{
		double frameTime = (double)gHeadlessForcedFrameTimeMs * ms_fTimeScale;

		m_snTimeInMillisecondsPauseMode = m_snTimeInMillisecondsPauseMode + frameTime;

		if ( GetIsPaused() )
			ms_fTimeStep = 0.0f;
		else
		{
			m_snTimeInMilliseconds = m_snTimeInMilliseconds + frameTime;
			m_snTimeInMillisecondsNonClipped = m_snTimeInMillisecondsNonClipped + frameTime;
			ms_fTimeStep = frameTime / 1000.0f * 50.0f;
		}
	}
	else
	{
		double nowMs = PlatformTime_GetMs();

		double updInMs = nowMs - g_oldPlatformTimeMs;

		g_oldPlatformTimeMs = nowMs;

		double updInMsScaled = GetIsPaused() ? updInMs : updInMs * ms_fTimeScale;

		double frameTime = updInMsScaled;

		m_snTimeInMillisecondsPauseMode = m_snTimeInMillisecondsPauseMode + frameTime;

		if ( GetIsPaused() )
			ms_fTimeStep = 0.0f;
		else
		{
			m_snTimeInMilliseconds = m_snTimeInMilliseconds + frameTime;
			m_snTimeInMillisecondsNonClipped = m_snTimeInMillisecondsNonClipped + frameTime;
			ms_fTimeStep = frameTime / 1000.0f * 50.0f;
		}
	}

	if ( ms_fTimeStep < 0.01f && !GetIsPaused() && !CSpecialFX::bSnapShotActive)
		ms_fTimeStep = 0.01f;

	ms_fTimeStepNonClipped = ms_fTimeStep;
	
	if ( !CRecordDataForGame::IsPlayingBack() )
	{
		ms_fTimeStep = Min(3.0f, ms_fTimeStep);

		if ( (m_snTimeInMilliseconds - m_snPreviousTimeInMilliseconds) > 60 )
			m_snTimeInMilliseconds = m_snPreviousTimeInMilliseconds + 60;
	}
  
	if ( CRecordDataForChase::IsRecording() )
	{
		ms_fTimeStep = 1.0f;
		m_snTimeInMilliseconds = m_snPreviousTimeInMilliseconds + 16;
	}
  
	m_FrameCounter++;
}
#endif

void CTimer::Suspend(void)
{
	if ( ++suspendDepth > 1 )
		return;

	g_suspendPlatformTimeMs = PlatformTime_GetMs();
}

void CTimer::Resume(void)
{
	if ( --suspendDepth != 0 )
		return;

	g_oldPlatformTimeMs += PlatformTime_GetMs() - g_suspendPlatformTimeMs;
}

uint32 CTimer::GetCyclesPerMillisecond(void)
{
	return 1;
}

uint32 CTimer::GetCurrentTimeInCycles(void)
{
	return (uint32)(PlatformTime_GetMs() - g_oldPlatformTimeMs);
}

bool CTimer::GetIsSlowMotionActive(void)
{
	return ms_fTimeScale < 1.0f;
}

void CTimer::Stop(void)
{
	m_snPreviousTimeInMilliseconds = m_snTimeInMilliseconds;
}

void CTimer::StartUserPause(void)
{
	m_UserPause = true;
}

void CTimer::EndUserPause(void)
{
	m_UserPause = false;
}

uint32 CTimer::GetCyclesPerFrame()
{
	return 20;
}

