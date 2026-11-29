#pragma once
// Per-step timers for the game-thread update (built with NVSMP_FRAMEPROF): what each step of Update and ActorManager::update
// costs a frame, averaged and written to the log every kReportFrames frames, with counts of the work done (process-list
// entries, actors scanned, nodes visited). Without the define every macro compiles to nothing.
#ifdef NVSMP_FRAMEPROF
#	include <windows.h>
namespace nvsmp::fprof
{
	enum Step
	{
		Total, FinishUpdate, RebuildPending, ActorUpdate, JointGaps, RaceMenu, FirstPerson, ProcessWalk, Sort, ActorScan,
		FirstPersonScan, WorldObjects, WorldRescan, Items, StandIns, Pushes, Grab, Impacts, Wind, Report, BeginUpdate, StepCount
	};
	inline const char* kStepNames[StepCount] = { "total", "finishUpdate (wait + write)", "rebuildIfPending", "ActorManager::update",
		"  joint gaps (stats)", "  race menu check", "  first-person 3D", "  process-list walk + Get3D", "  sort by distance",
		"  actor scans", "  first-person scan", "  world objects (all)", "    of which: rescan of cells", "  items: drop + collision LOD",
		"  stand-ins", "  projectiles + explosions", "  grab", "  impact sounds", "wind", "report", "beginUpdate / skinOnCpu" };
	enum Counter { ProcEntries, ProcLow, ProcWith3D, ActorsScanned, NodesVisited, Items_, WorldRefs, CounterCount };
	inline const char* kCounterNames[CounterCount] = { "process-list entries", "  of which low process", "actors with 3D",
		"actors scanned", "nodes visited", "items", "world refs looked at" };

	inline double gMs[StepCount] = {}, gMaxTotal = 0;
	inline double gCount[CounterCount] = {};
	inline unsigned gFrames = 0;
	constexpr unsigned kReportFrames = 300;

	inline double Now()
	{
		static LARGE_INTEGER f{};
		if (!f.QuadPart) QueryPerformanceFrequency(&f);
		LARGE_INTEGER t;
		QueryPerformanceCounter(&t);
		return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
	}
	struct Scope
	{
		Step step;
		double t0;
		explicit Scope(Step s) : step(s), t0(Now()) {}
		~Scope() { gMs[step] += Now() - t0; }
	};
}
#	define NVSMP_FSTEP(step) nvsmp::fprof::Scope nvsmpFStep##__LINE__(nvsmp::fprof::step)
#	define NVSMP_FCOUNT(counter, n) (nvsmp::fprof::gCount[nvsmp::fprof::counter] += (n))
#else
#	define NVSMP_FSTEP(step)
#	define NVSMP_FCOUNT(counter, n)
#endif
