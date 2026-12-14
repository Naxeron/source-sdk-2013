//========= tf2bench instrumented client.so profiling hooks =========//
//
// Zero-overhead when inactive (single boolean branch). Records:
//   1. Per-frame client stage timings aligned to CLOCK_MONOTONIC + demo tick
//   2. Per-HUD-panel self paint times (via vgui_controls Panel::PaintTraverse)
//   3. Per-particle-effect main-thread update & simulation timings
//   4. Granular COM_TimestampedLog markers during Init / PostInit / LevelInit
//
//===================================================================//

#ifndef TF2BENCH_PROF_H
#define TF2BENCH_PROF_H
#pragma once

#include <stdint.h>
#include <time.h>

inline uint64_t TF2Bench_NowNs()
{
	struct timespec ts;
	clock_gettime( CLOCK_MONOTONIC, &ts );
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

extern bool g_bTf2benchTraceActive;
extern bool g_bTf2benchTraceHud;
extern bool g_bTf2benchTraceParticles;
extern bool g_bTf2benchTraceModels;
extern bool g_bTf2benchTraceEntities;

enum TF2BenchStage_t
{
	TF2BENCH_STAGE_SIM_ENTS = 0,
	TF2BENCH_STAGE_THREADED_BONES,
	TF2BENCH_STAGE_TEMPENTS,
	TF2BENCH_STAGE_PARTICLES_SIM,
	TF2BENCH_STAGE_DRAW_WORLD,
	TF2BENCH_STAGE_DRAW_OPAQUE,
	TF2BENCH_STAGE_DRAW_TRANSLUCENT,
	TF2BENCH_STAGE_DRAW_HUD,
	TF2BENCH_STAGE_INTERP_ENTS,
	TF2BENCH_STAGE_VIEW_ONRENDER,
	TF2BENCH_STAGE_CLIENT_ANIMS,
	TF2BENCH_STAGE_DATA_CHANGED,
	TF2BENCH_STAGE_ADD_VIS_ENTS,
	TF2BENCH_STAGE_CLIENT_THINKS,
	TF2BENCH_STAGE_PRERENDER,
	TF2BENCH_STAGE_BUILD_WORLD,
	TF2BENCH_STAGE_BUILD_REND,
	TF2BENCH_STAGE_POST_SCENE,
};

enum TF2BenchEntityEvent_t
{
	TF2BENCH_ENT_THINK = 0,
	TF2BENCH_ENT_SIMULATE = 1,
	TF2BENCH_ENT_DATACHANGED = 2,
};

void TF2Bench_OnClientInit();
void TF2Bench_OnClientShutdown();
void TF2Bench_OnDemoPlaybackStop();

void TF2Bench_BeginNetUpdate();
void TF2Bench_EndNetUpdate();

void TF2Bench_BeginRenderStart();
void TF2Bench_EndRenderStart();

void TF2Bench_BeginViewRender();
void TF2Bench_EndViewRender();

void TF2Bench_AddStageNs( TF2BenchStage_t stage, uint64_t elapsedNs );

void TF2Bench_OnSetupBonesEnter( uint64_t &startNs, bool &bEntered, bool &bTimed );
void TF2Bench_OnSetupBonesWork( uint32_t boneMask );
void TF2Bench_OnSetupBonesExit( uint64_t startNs, bool bTimed, const char *pszClass, const char *pszModel );

void TF2Bench_OnDrawModelEnter( uint64_t &startNs, bool &bEntered, bool &bTimed );
void TF2Bench_OnDrawModelExit( uint64_t startNs, bool bTimed, const char *pszClass, const char *pszModel );

void TF2Bench_RecordParticleEffect( const char *pszName, uint64_t elapsedNs, bool bIsSim );
void TF2Bench_RecordEntityEvent( const char *pszClass, uint64_t elapsedNs, TF2BenchEntityEvent_t kind );

class CTF2BenchStageScope
{
public:
	explicit inline CTF2BenchStageScope( TF2BenchStage_t stage )
		: m_stage( stage ), m_active( g_bTf2benchTraceActive ), m_startNs( 0 )
	{
		if ( m_active )
		{
			m_startNs = TF2Bench_NowNs();
		}
	}

	inline ~CTF2BenchStageScope()
	{
		if ( m_active )
		{
			TF2Bench_AddStageNs( m_stage, TF2Bench_NowNs() - m_startNs );
		}
	}

private:
	TF2BenchStage_t m_stage;
	bool m_active;
	uint64_t m_startNs;
};

class CTF2BenchSetupBonesScope
{
public:
	inline CTF2BenchSetupBonesScope( const char *pszClass, const char *pszModel )
		: m_startNs( 0 ), m_pszClass( pszClass ), m_pszModel( pszModel ), m_entered( false ), m_timed( false )
	{
		if ( g_bTf2benchTraceActive )
		{
			TF2Bench_OnSetupBonesEnter( m_startNs, m_entered, m_timed );
		}
	}

	inline ~CTF2BenchSetupBonesScope()
	{
		if ( m_entered )
		{
			TF2Bench_OnSetupBonesExit( m_startNs, m_timed, m_pszClass, m_pszModel );
		}
	}

private:
	uint64_t m_startNs;
	const char *m_pszClass;
	const char *m_pszModel;
	bool m_entered;
	bool m_timed;
};

class CTF2BenchDrawModelScope
{
public:
	inline CTF2BenchDrawModelScope( const char *pszClass, const char *pszModel )
		: m_startNs( 0 ), m_pszClass( pszClass ), m_pszModel( pszModel ), m_entered( false ), m_timed( false )
	{
		if ( g_bTf2benchTraceActive )
		{
			TF2Bench_OnDrawModelEnter( m_startNs, m_entered, m_timed );
		}
	}

	inline ~CTF2BenchDrawModelScope()
	{
		if ( m_entered )
		{
			TF2Bench_OnDrawModelExit( m_startNs, m_timed, m_pszClass, m_pszModel );
		}
	}

private:
	uint64_t m_startNs;
	const char *m_pszClass;
	const char *m_pszModel;
	bool m_entered;
	bool m_timed;
};

#endif // TF2BENCH_PROF_H
