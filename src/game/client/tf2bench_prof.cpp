//========= tf2bench instrumented client.so profiling hooks =========//

#include "cbase.h"
#include "tf2bench_prof.h"

#include <algorithm>
#include <atomic>
#include <errno.h>
#include <mutex>
#include <stdio.h>
#include <string.h>
#include <string>
#include <unordered_map>
#include <vector>

#include "tier0/threadtools.h"

// Hook exported by vgui_controls/Panel.cpp
typedef void ( *TF2BenchHudPaintRecordFn )( const char *pszParent, const char *pszPanel, uint64_t nSelfNs );
extern bool g_bTf2benchHudHookActive;
extern TF2BenchHudPaintRecordFn g_pfnTf2benchHudRecord;

bool g_bTf2benchTraceActive = false;
bool g_bTf2benchTraceHud = true;
bool g_bTf2benchTraceParticles = true;
bool g_bTf2benchTraceModels = true;
bool g_bTf2benchTraceEntities = true;

static ConVar tf2bench_prof_version( "tf2bench_prof_version", "2", 0, "tf2bench instrumented client.so profiler version" );
static ConVar tf2bench_trace_hud( "tf2bench_trace_hud", "1", 0, "Record per-HUD-panel self paint time during tf2bench trace" );
static ConVar tf2bench_trace_particles( "tf2bench_trace_particles", "1", 0, "Record per-particle-effect update/sim time during tf2bench trace" );
static ConVar tf2bench_trace_models( "tf2bench_trace_models", "1", 0, "Record per-model SetupBones/DrawModel self time during tf2bench trace" );
static ConVar tf2bench_trace_entities( "tf2bench_trace_entities", "1", 0, "Record per-entity-class ClientThink/Simulate/OnDataChanged time during tf2bench trace" );

namespace
{

struct FrameRecord
{
	uint32_t frame_idx;
	int32_t demo_tick;
	uint64_t t_start_ns;
	uint64_t t_end_ns;
	uint32_t view_render_ns;
	uint32_t render_start_ns;
	uint32_t sim_ents_ns;
	uint32_t threaded_bones_ns;
	uint32_t tempents_ns;
	uint32_t particles_sim_ns;
	uint32_t draw_world_ns;
	uint32_t draw_opaque_ns;
	uint32_t draw_translucent_ns;
	uint32_t draw_hud_ns;
	uint32_t net_update_ns;
	uint32_t setup_bones_ns;
	uint32_t setup_bones_calls;
	uint32_t draw_model_ns;
	uint32_t draw_model_calls;
	// v2 sub-stage breakdown of OnRenderStart & View_Render
	uint32_t interp_ents_ns;
	uint32_t view_onrender_ns;
	uint32_t client_anims_ns;
	uint32_t data_changed_ns;
	uint32_t add_vis_ents_ns;
	uint32_t client_thinks_ns;
	uint32_t prerender_ns;
	uint32_t build_world_ns;
	uint32_t build_rend_ns;
	uint32_t post_scene_ns;
};

struct HudPanelStat
{
	char name[96];
	uint64_t calls;
	uint64_t total_ns;
	uint64_t peak_call_ns;
	uint64_t cur_frame_ns;
	uint64_t peak_frame_ns;
	uint32_t last_frame_idx;
	int32_t peak_tick;
};

struct ParticleStat
{
	char name[96];
	uint64_t updates;
	uint64_t update_ns;
	uint64_t sims;
	uint64_t sim_ns;
	uint64_t peak_ns;
	int32_t peak_tick;
};

struct ModelStat
{
	char name[144];
	uint64_t bones_calls;
	uint64_t bones_rebuilds;
	uint64_t bones_ns;
	uint64_t bones_peak_ns;
	int32_t bones_peak_tick;
	uint32_t bone_mask_or;
	uint64_t draw_calls;
	uint64_t draw_ns;
	uint64_t draw_peak_ns;
	int32_t draw_peak_tick;
};

struct EntityStat
{
	char name[64];
	uint64_t think_calls;
	uint64_t think_ns;
	uint64_t think_peak_ns;
	uint64_t sim_calls;
	uint64_t sim_ns;
	uint64_t sim_peak_ns;
	uint64_t dc_calls;
	uint64_t dc_ns;
	uint64_t dc_peak_ns;
	uint64_t peak_ns;
	int32_t peak_tick;
};

static std::string g_sTracePrefix;
static std::vector<FrameRecord> g_Frames;
static FrameRecord g_CurFrame;
static std::atomic<uint32_t> g_CurSetupBonesCalls( 0 );
static uint32_t g_nFrameCounter = 0;

static uint64_t g_nNetUpdateStartNs = 0;
static bool g_bInNetUpdate = false;
static uint64_t g_nRenderStartNs = 0;
static bool g_bInRenderStart = false;
static uint64_t g_nViewRenderStartNs = 0;
static bool g_bInViewRender = false;

static const int kMaxNestDepth = 32;
static thread_local int g_nSetupBonesDepth = 0;
static thread_local uint64_t g_SetupBonesChildNs[kMaxNestDepth] = { 0 };
static thread_local bool g_SetupBonesWorked[kMaxNestDepth] = { false };
static thread_local uint32_t g_SetupBonesMask[kMaxNestDepth] = { 0 };

static thread_local int g_nDrawModelDepth = 0;
static thread_local uint64_t g_DrawModelChildNs[kMaxNestDepth] = { 0 };

static std::unordered_map<uint64_t, HudPanelStat> g_HudStats;
static std::unordered_map<uint64_t, ParticleStat> g_ParticleStats;
static std::unordered_map<uint64_t, ModelStat> g_ModelStats;
static std::unordered_map<uint64_t, EntityStat> g_EntityStats;
static std::mutex g_ParticleMutex;

static inline uint64_t HashKey( const char *a, const char *b )
{
	uint64_t h = 14695981039346656037ULL;
	if ( a && a[0] )
	{
		for ( const unsigned char *p = (const unsigned char *)a; *p; ++p )
		{
			h ^= *p;
			h *= 1099511628211ULL;
		}
		h ^= (unsigned char)'/';
		h *= 1099511628211ULL;
	}
	if ( b )
	{
		for ( const unsigned char *p = (const unsigned char *)b; *p; ++p )
		{
			h ^= *p;
			h *= 1099511628211ULL;
		}
	}
	return h;
}

static inline void SanitizeCsvField( char *out, size_t outSize, const char *a, const char *b )
{
	size_t pos = 0;
	auto append = [&]( const char *s )
	{
		if ( !s )
			return;
		for ( ; *s && pos + 1 < outSize; ++s )
		{
			char ch = *s;
			if ( ch == ',' || ch == '\n' || ch == '\r' || ch == '"' )
				ch = '_';
			out[pos++] = ch;
		}
	};
	if ( a && a[0] )
	{
		append( a );
		if ( pos + 1 < outSize )
			out[pos++] = '/';
	}
	append( ( b && b[0] ) ? b : "(unnamed)" );
	out[pos] = '\0';
}

static inline uint32_t ClampU32( uint64_t v )
{
	return v > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)v;
}

static inline void AddU32Sat( uint32_t &dst, uint64_t add )
{
	uint64_t sum = (uint64_t)dst + add;
	dst = ClampU32( sum );
}

static inline int32_t CurrentDemoTick()
{
	if ( engine && engine->IsPlayingDemo() )
	{
		return engine->GetDemoPlaybackTick();
	}
	return -1;
}

static void ResetCurrentFrame()
{
	memset( &g_CurFrame, 0, sizeof( g_CurFrame ) );
	g_CurSetupBonesCalls.store( 0, std::memory_order_relaxed );
}

static void RecordHudPaint( const char *pszParent, const char *pszPanel, uint64_t nSelfNs )
{
	if ( !g_bTf2benchTraceActive || !g_bTf2benchTraceHud )
		return;
	if ( !ThreadInMainThread() )
		return;

	uint64_t key = HashKey( pszParent, pszPanel );
	auto it = g_HudStats.find( key );
	if ( it == g_HudStats.end() )
	{
		HudPanelStat st;
		memset( &st, 0, sizeof( st ) );
		SanitizeCsvField( st.name, sizeof( st.name ), pszParent, pszPanel );
		st.last_frame_idx = g_nFrameCounter;
		it = g_HudStats.emplace( key, st ).first;
	}

	HudPanelStat &st = it->second;
	st.calls += 1;
	st.total_ns += nSelfNs;
	if ( nSelfNs > st.peak_call_ns )
	{
		st.peak_call_ns = nSelfNs;
		st.peak_tick = CurrentDemoTick();
	}
	if ( st.last_frame_idx != g_nFrameCounter )
	{
		if ( st.cur_frame_ns > st.peak_frame_ns )
		{
			st.peak_frame_ns = st.cur_frame_ns;
		}
		st.cur_frame_ns = nSelfNs;
		st.last_frame_idx = g_nFrameCounter;
	}
	else
	{
		st.cur_frame_ns += nSelfNs;
	}
}

static void FlushTrace()
{
	if ( g_sTracePrefix.empty() )
		return;

	const uint64_t nFrames = g_Frames.size();

	// 1. Per-frame CSV
	{
		std::string path = g_sTracePrefix + ".csv";
		FILE *fp = fopen( path.c_str(), "wb" );
		if ( !fp )
		{
			Warning( "tf2bench_prof: failed to write %s (%s)\n", path.c_str(), strerror( errno ) );
		}
		else
		{
			fprintf( fp,
				"frame,demo_tick,t_start_ns,t_end_ns,view_render_us,render_start_us,sim_ents_us,"
				"threaded_bones_us,tempents_us,particles_sim_us,draw_world_us,draw_opaque_us,"
				"draw_translucent_us,draw_hud_us,net_update_us,setup_bones_us,setup_bones_calls,"
				"draw_model_us,draw_model_calls,"
				"interp_ents_us,view_onrender_us,client_anims_us,data_changed_us,add_vis_ents_us,"
				"client_thinks_us,prerender_us,build_world_us,build_rend_us,post_scene_us\n" );
			for ( size_t i = 0; i < g_Frames.size(); ++i )
			{
				const FrameRecord &r = g_Frames[i];
				fprintf( fp,
					"%u,%d,%llu,%llu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%.2f,%u,"
					"%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n",
					r.frame_idx,
					r.demo_tick,
					(unsigned long long)r.t_start_ns,
					(unsigned long long)r.t_end_ns,
					r.view_render_ns / 1000.0,
					r.render_start_ns / 1000.0,
					r.sim_ents_ns / 1000.0,
					r.threaded_bones_ns / 1000.0,
					r.tempents_ns / 1000.0,
					r.particles_sim_ns / 1000.0,
					r.draw_world_ns / 1000.0,
					r.draw_opaque_ns / 1000.0,
					r.draw_translucent_ns / 1000.0,
					r.draw_hud_ns / 1000.0,
					r.net_update_ns / 1000.0,
					r.setup_bones_ns / 1000.0,
					r.setup_bones_calls,
					r.draw_model_ns / 1000.0,
					r.draw_model_calls,
					r.interp_ents_ns / 1000.0,
					r.view_onrender_ns / 1000.0,
					r.client_anims_ns / 1000.0,
					r.data_changed_ns / 1000.0,
					r.add_vis_ents_ns / 1000.0,
					r.client_thinks_ns / 1000.0,
					r.prerender_ns / 1000.0,
					r.build_world_ns / 1000.0,
					r.build_rend_ns / 1000.0,
					r.post_scene_ns / 1000.0 );
			}
			fclose( fp );
		}
	}

	// 2. Per-HUD-panel self paint CSV
	if ( !g_HudStats.empty() )
	{
		std::vector<HudPanelStat> sorted;
		sorted.reserve( g_HudStats.size() );
		for ( auto &kv : g_HudStats )
		{
			HudPanelStat st = kv.second;
			if ( st.cur_frame_ns > st.peak_frame_ns )
				st.peak_frame_ns = st.cur_frame_ns;
			sorted.push_back( st );
		}
		std::sort( sorted.begin(), sorted.end(), []( const HudPanelStat &a, const HudPanelStat &b ) {
			return a.total_ns > b.total_ns;
		} );

		std::string path = g_sTracePrefix + ".hud.csv";
		FILE *fp = fopen( path.c_str(), "wb" );
		if ( !fp )
		{
			Warning( "tf2bench_prof: failed to write %s (%s)\n", path.c_str(), strerror( errno ) );
		}
		else
		{
			fprintf( fp, "panel,calls,self_ms,avg_frame_us,avg_call_us,peak_call_us,peak_frame_us,peak_tick\n" );
			for ( const HudPanelStat &st : sorted )
			{
				double selfMs = st.total_ns / 1e6;
				double avgFrameUs = nFrames > 0 ? ( st.total_ns / 1e3 ) / (double)nFrames : 0.0;
				double avgCallUs = st.calls > 0 ? ( st.total_ns / 1e3 ) / (double)st.calls : 0.0;
				fprintf( fp, "%s,%llu,%.4f,%.3f,%.3f,%.2f,%.2f,%d\n",
					st.name,
					(unsigned long long)st.calls,
					selfMs,
					avgFrameUs,
					avgCallUs,
					st.peak_call_ns / 1e3,
					st.peak_frame_ns / 1e3,
					st.peak_tick );
			}
			fclose( fp );
		}
	}

	// 3. Per-particle-effect CSV
	if ( !g_ParticleStats.empty() )
	{
		std::vector<ParticleStat> sorted;
		{
			std::lock_guard<std::mutex> lock( g_ParticleMutex );
			sorted.reserve( g_ParticleStats.size() );
			for ( const auto &kv : g_ParticleStats )
			{
				sorted.push_back( kv.second );
			}
		}
		std::sort( sorted.begin(), sorted.end(), []( const ParticleStat &a, const ParticleStat &b ) {
			return ( a.update_ns + a.sim_ns ) > ( b.update_ns + b.sim_ns );
		} );

		std::string path = g_sTracePrefix + ".particles.csv";
		FILE *fp = fopen( path.c_str(), "wb" );
		if ( !fp )
		{
			Warning( "tf2bench_prof: failed to write %s (%s)\n", path.c_str(), strerror( errno ) );
		}
		else
		{
			fprintf( fp, "effect,updates,update_ms,sims,sim_ms,total_ms,avg_frame_us,peak_us,peak_tick\n" );
			for ( const ParticleStat &st : sorted )
			{
				uint64_t totalNs = st.update_ns + st.sim_ns;
				double avgFrameUs = nFrames > 0 ? ( totalNs / 1e3 ) / (double)nFrames : 0.0;
				fprintf( fp, "%s,%llu,%.4f,%llu,%.4f,%.4f,%.3f,%.2f,%d\n",
					st.name,
					(unsigned long long)st.updates,
					st.update_ns / 1e6,
					(unsigned long long)st.sims,
					st.sim_ns / 1e6,
					totalNs / 1e6,
					avgFrameUs,
					st.peak_ns / 1e3,
					st.peak_tick );
			}
			fclose( fp );
		}
	}

	// 4. Per-model SetupBones & DrawModel CSV
	if ( !g_ModelStats.empty() )
	{
		std::vector<ModelStat> sorted;
		sorted.reserve( g_ModelStats.size() );
		for ( const auto &kv : g_ModelStats )
		{
			sorted.push_back( kv.second );
		}
		std::sort( sorted.begin(), sorted.end(), []( const ModelStat &a, const ModelStat &b ) {
			return ( a.bones_ns + a.draw_ns ) > ( b.bones_ns + b.draw_ns );
		} );

		std::string path = g_sTracePrefix + ".models.csv";
		FILE *fp = fopen( path.c_str(), "wb" );
		if ( !fp )
		{
			Warning( "tf2bench_prof: failed to write %s (%s)\n", path.c_str(), strerror( errno ) );
		}
		else
		{
			fprintf( fp,
				"model,bones_calls,bones_rebuilds,bones_ms,bones_avg_frame_us,bones_peak_us,bones_peak_tick,"
				"bone_mask_hex,draw_calls,draw_ms,draw_avg_frame_us,draw_peak_us,draw_peak_tick,total_avg_frame_us\n" );
			for ( const ModelStat &st : sorted )
			{
				double bonesUsF = nFrames > 0 ? ( st.bones_ns / 1e3 ) / (double)nFrames : 0.0;
				double drawUsF = nFrames > 0 ? ( st.draw_ns / 1e3 ) / (double)nFrames : 0.0;
				fprintf( fp, "%s,%llu,%llu,%.4f,%.3f,%.2f,%d,0x%08x,%llu,%.4f,%.3f,%.2f,%d,%.3f\n",
					st.name,
					(unsigned long long)st.bones_calls,
					(unsigned long long)st.bones_rebuilds,
					st.bones_ns / 1e6,
					bonesUsF,
					st.bones_peak_ns / 1e3,
					st.bones_peak_tick,
					st.bone_mask_or,
					(unsigned long long)st.draw_calls,
					st.draw_ns / 1e6,
					drawUsF,
					st.draw_peak_ns / 1e3,
					st.draw_peak_tick,
					bonesUsF + drawUsF );
			}
			fclose( fp );
		}
	}

	// 5. Per-entity-class ClientThink / Simulate / OnDataChanged CSV
	if ( !g_EntityStats.empty() )
	{
		std::vector<EntityStat> sorted;
		sorted.reserve( g_EntityStats.size() );
		for ( const auto &kv : g_EntityStats )
		{
			sorted.push_back( kv.second );
		}
		std::sort( sorted.begin(), sorted.end(), []( const EntityStat &a, const EntityStat &b ) {
			return ( a.think_ns + a.sim_ns + a.dc_ns ) > ( b.think_ns + b.sim_ns + b.dc_ns );
		} );

		std::string path = g_sTracePrefix + ".entities.csv";
		FILE *fp = fopen( path.c_str(), "wb" );
		if ( !fp )
		{
			Warning( "tf2bench_prof: failed to write %s (%s)\n", path.c_str(), strerror( errno ) );
		}
		else
		{
			fprintf( fp,
				"classname,think_calls,think_ms,think_avg_frame_us,think_peak_us,"
				"sim_calls,sim_ms,sim_avg_frame_us,sim_peak_us,"
				"dc_calls,dc_ms,dc_avg_frame_us,dc_peak_us,total_ms,avg_frame_us,peak_us,peak_tick\n" );
			for ( const EntityStat &st : sorted )
			{
				uint64_t totalNs = st.think_ns + st.sim_ns + st.dc_ns;
				double invF = nFrames > 0 ? 1.0 / (double)nFrames : 0.0;
				fprintf( fp, "%s,%llu,%.4f,%.3f,%.2f,%llu,%.4f,%.3f,%.2f,%llu,%.4f,%.3f,%.2f,%.4f,%.3f,%.2f,%d\n",
					st.name,
					(unsigned long long)st.think_calls,
					st.think_ns / 1e6,
					( st.think_ns / 1e3 ) * invF,
					st.think_peak_ns / 1e3,
					(unsigned long long)st.sim_calls,
					st.sim_ns / 1e6,
					( st.sim_ns / 1e3 ) * invF,
					st.sim_peak_ns / 1e3,
					(unsigned long long)st.dc_calls,
					st.dc_ns / 1e6,
					( st.dc_ns / 1e3 ) * invF,
					st.dc_peak_ns / 1e3,
					totalNs / 1e6,
					( totalNs / 1e3 ) * invF,
					st.peak_ns / 1e3,
					st.peak_tick );
			}
			fclose( fp );
		}
	}

	Msg( "TF2BENCH_TRACE_SAVED frames=%llu hud_panels=%zu particle_effects=%zu models=%zu entities=%zu\n",
		(unsigned long long)nFrames, g_HudStats.size(), g_ParticleStats.size(),
		g_ModelStats.size(), g_EntityStats.size() );
}

static void StopTrace()
{
	if ( !g_bTf2benchTraceActive )
		return;
	g_bTf2benchTraceActive = false;
	g_bTf2benchHudHookActive = false;
	g_bInNetUpdate = false;
	g_bInRenderStart = false;
	g_bInViewRender = false;
	FlushTrace();
}

} // namespace

void TF2Bench_OnClientInit()
{
	g_pfnTf2benchHudRecord = &RecordHudPaint;
	g_bTf2benchHudHookActive = false;
}

void TF2Bench_OnClientShutdown()
{
	StopTrace();
	g_bTf2benchHudHookActive = false;
	g_pfnTf2benchHudRecord = NULL;
}

void TF2Bench_OnDemoPlaybackStop()
{
	StopTrace();
}

void TF2Bench_BeginNetUpdate()
{
	if ( !g_bTf2benchTraceActive )
		return;
	g_nNetUpdateStartNs = TF2Bench_NowNs();
	g_bInNetUpdate = true;
}

void TF2Bench_EndNetUpdate()
{
	if ( !g_bInNetUpdate )
		return;
	g_bInNetUpdate = false;
	if ( !g_bTf2benchTraceActive )
		return;
	AddU32Sat( g_CurFrame.net_update_ns, TF2Bench_NowNs() - g_nNetUpdateStartNs );
}

void TF2Bench_BeginRenderStart()
{
	if ( !g_bTf2benchTraceActive )
		return;
	g_nRenderStartNs = TF2Bench_NowNs();
	g_bInRenderStart = true;
}

void TF2Bench_EndRenderStart()
{
	if ( !g_bInRenderStart )
		return;
	g_bInRenderStart = false;
	if ( !g_bTf2benchTraceActive )
		return;
	AddU32Sat( g_CurFrame.render_start_ns, TF2Bench_NowNs() - g_nRenderStartNs );
}

void TF2Bench_BeginViewRender()
{
	if ( !g_bTf2benchTraceActive )
		return;
	g_nViewRenderStartNs = TF2Bench_NowNs();
	g_CurFrame.t_start_ns = g_nViewRenderStartNs;
	g_bInViewRender = true;
}

void TF2Bench_EndViewRender()
{
	if ( !g_bInViewRender )
		return;
	g_bInViewRender = false;
	if ( !g_bTf2benchTraceActive )
		return;

	uint64_t endNs = TF2Bench_NowNs();
	g_CurFrame.frame_idx = g_nFrameCounter++;
	g_CurFrame.demo_tick = CurrentDemoTick();
	g_CurFrame.t_end_ns = endNs;
	g_CurFrame.view_render_ns = ClampU32( endNs - g_nViewRenderStartNs );
	g_CurFrame.setup_bones_calls = g_CurSetupBonesCalls.load( std::memory_order_relaxed );

	g_Frames.push_back( g_CurFrame );
	ResetCurrentFrame();
}

void TF2Bench_AddStageNs( TF2BenchStage_t stage, uint64_t elapsedNs )
{
	if ( !g_bTf2benchTraceActive || !ThreadInMainThread() )
		return;
	switch ( stage )
	{
	case TF2BENCH_STAGE_SIM_ENTS:         AddU32Sat( g_CurFrame.sim_ents_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_THREADED_BONES:   AddU32Sat( g_CurFrame.threaded_bones_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_TEMPENTS:         AddU32Sat( g_CurFrame.tempents_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_PARTICLES_SIM:    AddU32Sat( g_CurFrame.particles_sim_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_DRAW_WORLD:       AddU32Sat( g_CurFrame.draw_world_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_DRAW_OPAQUE:      AddU32Sat( g_CurFrame.draw_opaque_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_DRAW_TRANSLUCENT: AddU32Sat( g_CurFrame.draw_translucent_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_DRAW_HUD:         AddU32Sat( g_CurFrame.draw_hud_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_INTERP_ENTS:      AddU32Sat( g_CurFrame.interp_ents_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_VIEW_ONRENDER:    AddU32Sat( g_CurFrame.view_onrender_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_CLIENT_ANIMS:     AddU32Sat( g_CurFrame.client_anims_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_DATA_CHANGED:     AddU32Sat( g_CurFrame.data_changed_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_ADD_VIS_ENTS:     AddU32Sat( g_CurFrame.add_vis_ents_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_CLIENT_THINKS:    AddU32Sat( g_CurFrame.client_thinks_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_PRERENDER:        AddU32Sat( g_CurFrame.prerender_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_BUILD_WORLD:      AddU32Sat( g_CurFrame.build_world_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_BUILD_REND:       AddU32Sat( g_CurFrame.build_rend_ns, elapsedNs ); break;
	case TF2BENCH_STAGE_POST_SCENE:       AddU32Sat( g_CurFrame.post_scene_ns, elapsedNs ); break;
	}
}

void TF2Bench_OnSetupBonesEnter( uint64_t &startNs, bool &bEntered, bool &bTimed )
{
	g_CurSetupBonesCalls.fetch_add( 1, std::memory_order_relaxed );
	if ( !ThreadInMainThread() )
	{
		bEntered = false;
		bTimed = false;
		return;
	}
	bEntered = true;
	int depth = g_nSetupBonesDepth++;
	if ( depth < kMaxNestDepth )
	{
		g_SetupBonesChildNs[depth] = 0;
		g_SetupBonesWorked[depth] = false;
		g_SetupBonesMask[depth] = 0;
	}
	if ( depth == 0 || g_bTf2benchTraceModels )
	{
		startNs = TF2Bench_NowNs();
		bTimed = true;
	}
	else
	{
		bTimed = false;
	}
}

void TF2Bench_OnSetupBonesWork( uint32_t boneMask )
{
	if ( !g_bTf2benchTraceActive || !ThreadInMainThread() )
		return;
	int depth = g_nSetupBonesDepth - 1;
	if ( depth >= 0 && depth < kMaxNestDepth )
	{
		g_SetupBonesWorked[depth] = true;
		g_SetupBonesMask[depth] |= boneMask;
	}
}

void TF2Bench_OnSetupBonesExit( uint64_t startNs, bool bTimed, const char *pszClass, const char *pszModel )
{
	int depth = --g_nSetupBonesDepth;
	if ( !bTimed || !g_bTf2benchTraceActive )
		return;

	uint64_t elapsed = TF2Bench_NowNs() - startNs;
	if ( depth == 0 )
	{
		AddU32Sat( g_CurFrame.setup_bones_ns, elapsed );
	}
	else if ( depth > 0 && depth <= kMaxNestDepth )
	{
		g_SetupBonesChildNs[depth - 1] += elapsed;
	}

	if ( g_bTf2benchTraceModels )
	{
		uint64_t childNs = ( depth >= 0 && depth < kMaxNestDepth ) ? g_SetupBonesChildNs[depth] : 0;
		uint64_t selfNs = elapsed > childNs ? ( elapsed - childNs ) : 0;
		bool worked = ( depth >= 0 && depth < kMaxNestDepth ) ? g_SetupBonesWorked[depth] : false;
		uint32_t mask = ( depth >= 0 && depth < kMaxNestDepth ) ? g_SetupBonesMask[depth] : 0;

		uint64_t key = HashKey( pszClass, pszModel );
		auto it = g_ModelStats.find( key );
		if ( it == g_ModelStats.end() )
		{
			ModelStat st;
			memset( &st, 0, sizeof( st ) );
			SanitizeCsvField( st.name, sizeof( st.name ), pszClass, pszModel );
			it = g_ModelStats.emplace( key, st ).first;
		}
		ModelStat &st = it->second;
		st.bones_calls += 1;
		st.bones_ns += selfNs;
		if ( worked )
		{
			st.bones_rebuilds += 1;
			st.bone_mask_or |= mask;
		}
		if ( selfNs > st.bones_peak_ns )
		{
			st.bones_peak_ns = selfNs;
			st.bones_peak_tick = CurrentDemoTick();
		}
	}
}

void TF2Bench_OnDrawModelEnter( uint64_t &startNs, bool &bEntered, bool &bTimed )
{
	if ( !ThreadInMainThread() )
	{
		bEntered = false;
		bTimed = false;
		return;
	}
	bEntered = true;
	g_CurFrame.draw_model_calls += 1;
	int depth = g_nDrawModelDepth++;
	if ( depth < kMaxNestDepth )
	{
		g_DrawModelChildNs[depth] = 0;
	}
	if ( depth == 0 || g_bTf2benchTraceModels )
	{
		startNs = TF2Bench_NowNs();
		bTimed = true;
	}
	else
	{
		bTimed = false;
	}
}

void TF2Bench_OnDrawModelExit( uint64_t startNs, bool bTimed, const char *pszClass, const char *pszModel )
{
	int depth = --g_nDrawModelDepth;
	if ( !bTimed || !g_bTf2benchTraceActive )
		return;

	uint64_t elapsed = TF2Bench_NowNs() - startNs;
	if ( depth == 0 )
	{
		AddU32Sat( g_CurFrame.draw_model_ns, elapsed );
	}
	else if ( depth > 0 && depth <= kMaxNestDepth )
	{
		g_DrawModelChildNs[depth - 1] += elapsed;
	}

	if ( g_bTf2benchTraceModels )
	{
		uint64_t childNs = ( depth >= 0 && depth < kMaxNestDepth ) ? g_DrawModelChildNs[depth] : 0;
		uint64_t selfNs = elapsed > childNs ? ( elapsed - childNs ) : 0;

		uint64_t key = HashKey( pszClass, pszModel );
		auto it = g_ModelStats.find( key );
		if ( it == g_ModelStats.end() )
		{
			ModelStat st;
			memset( &st, 0, sizeof( st ) );
			SanitizeCsvField( st.name, sizeof( st.name ), pszClass, pszModel );
			it = g_ModelStats.emplace( key, st ).first;
		}
		ModelStat &st = it->second;
		st.draw_calls += 1;
		st.draw_ns += selfNs;
		if ( selfNs > st.draw_peak_ns )
		{
			st.draw_peak_ns = selfNs;
			st.draw_peak_tick = CurrentDemoTick();
		}
	}
}

void TF2Bench_RecordParticleEffect( const char *pszName, uint64_t elapsedNs, bool bIsSim )
{
	if ( !g_bTf2benchTraceActive || !g_bTf2benchTraceParticles )
		return;

	uint64_t key = HashKey( NULL, pszName );
	std::lock_guard<std::mutex> lock( g_ParticleMutex );
	auto it = g_ParticleStats.find( key );
	if ( it == g_ParticleStats.end() )
	{
		ParticleStat st;
		memset( &st, 0, sizeof( st ) );
		SanitizeCsvField( st.name, sizeof( st.name ), NULL, pszName );
		it = g_ParticleStats.emplace( key, st ).first;
	}
	ParticleStat &st = it->second;
	if ( bIsSim )
	{
		st.sims += 1;
		st.sim_ns += elapsedNs;
	}
	else
	{
		st.updates += 1;
		st.update_ns += elapsedNs;
	}
	if ( elapsedNs > st.peak_ns )
	{
		st.peak_ns = elapsedNs;
		st.peak_tick = CurrentDemoTick();
	}
}

void TF2Bench_RecordEntityEvent( const char *pszClass, uint64_t elapsedNs, TF2BenchEntityEvent_t kind )
{
	if ( !g_bTf2benchTraceActive || !g_bTf2benchTraceEntities || !ThreadInMainThread() )
		return;

	uint64_t key = HashKey( NULL, pszClass );
	auto it = g_EntityStats.find( key );
	if ( it == g_EntityStats.end() )
	{
		EntityStat st;
		memset( &st, 0, sizeof( st ) );
		SanitizeCsvField( st.name, sizeof( st.name ), NULL, pszClass );
		it = g_EntityStats.emplace( key, st ).first;
	}
	EntityStat &st = it->second;
	switch ( kind )
	{
	case TF2BENCH_ENT_THINK:
		st.think_calls += 1;
		st.think_ns += elapsedNs;
		if ( elapsedNs > st.think_peak_ns ) st.think_peak_ns = elapsedNs;
		break;
	case TF2BENCH_ENT_SIMULATE:
		st.sim_calls += 1;
		st.sim_ns += elapsedNs;
		if ( elapsedNs > st.sim_peak_ns ) st.sim_peak_ns = elapsedNs;
		break;
	case TF2BENCH_ENT_DATACHANGED:
		st.dc_calls += 1;
		st.dc_ns += elapsedNs;
		if ( elapsedNs > st.dc_peak_ns ) st.dc_peak_ns = elapsedNs;
		break;
	}
	if ( elapsedNs > st.peak_ns )
	{
		st.peak_ns = elapsedNs;
		st.peak_tick = CurrentDemoTick();
	}
}

CON_COMMAND( tf2bench_trace_start, "Start tf2bench per-frame client profiler trace: tf2bench_trace_start <output_prefix>" )
{
	if ( args.ArgC() < 2 || !args.Arg( 1 )[0] )
	{
		Warning( "Usage: tf2bench_trace_start <output_prefix>\n" );
		return;
	}
	if ( g_bTf2benchTraceActive )
	{
		StopTrace();
	}

	g_sTracePrefix = args.Arg( 1 );
	g_Frames.clear();
	g_Frames.reserve( 131072 );
	g_HudStats.clear();
	g_HudStats.reserve( 512 );
	g_ModelStats.clear();
	g_ModelStats.reserve( 1024 );
	g_EntityStats.clear();
	g_EntityStats.reserve( 256 );
	{
		std::lock_guard<std::mutex> lock( g_ParticleMutex );
		g_ParticleStats.clear();
		g_ParticleStats.reserve( 512 );
	}
	ResetCurrentFrame();
	g_nFrameCounter = 0;
	g_bInNetUpdate = false;
	g_bInRenderStart = false;
	g_bInViewRender = false;
	g_bTf2benchTraceHud = tf2bench_trace_hud.GetBool();
	g_bTf2benchTraceParticles = tf2bench_trace_particles.GetBool();
	g_bTf2benchTraceModels = tf2bench_trace_models.GetBool();
	g_bTf2benchTraceEntities = tf2bench_trace_entities.GetBool();
	g_bTf2benchHudHookActive = g_bTf2benchTraceHud;
	g_bTf2benchTraceActive = true;
}

CON_COMMAND( tf2bench_trace_stop, "Stop tf2bench per-frame client profiler trace and flush CSV files" )
{
	StopTrace();
}
