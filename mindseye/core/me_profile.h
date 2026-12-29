#pragma once

#if defined(TRACY_ENABLE)
#include "tracy/Tracy.hpp"

#define ME_PROFILER_INIT() tracy::StartupProfiler()
#define ME_PROFILER_DISPOSE() tracy::ShutdownProfiler()
#define ME_PROFILE_SCOPE(name) ZoneNamedN(___tracy_scoped_zone, name, tracy::IsProfilerStarted())
#define ME_PROFILE_FUNCTION() ZoneNamed(___tracy_scoped_zone, tracy::IsProfilerStarted())
#define ME_PROFILE_FRAME_MARKER() FrameMark
#else
#define ME_PROFILER_INIT() ((void)0)
#define ME_PROFILER_DISPOSE() ((void)0)
#define ME_PROFILE_SCOPE(name) ((void)0)
#define ME_PROFILE_FUNCTION() ((void)0)
#define ME_PROFILE_FRAME_MARKER() ((void)0)
#endif

struct EngineContext;

struct meProfilerSystem
{
    bool Init(EngineContext*)
    {
        ME_PROFILER_INIT();
        return true;
    }
};
