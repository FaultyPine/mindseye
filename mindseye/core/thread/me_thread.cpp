#include "core/me_profile.h"

#include "me_thread.h"
#include "core/me_defines.h"

bool meMainThreadNameSystem::Init(EngineContext*)
{
    meThreadSetName("Engine Main Thread");
    return true;
}

#ifdef _WIN32
//#include <windows.h> // pch

#pragma pack(push,8)
typedef struct tagTHREADNAME_INFO
{
	DWORD dwType; // Must be 0x1000.
	LPCSTR szName; // Pointer to name (in user addr space).
	DWORD dwThreadID; // Thread ID (-1=caller thread).
	DWORD dwFlags; // Reserved for future use, must be zero.
} THREADNAME_INFO;
#pragma pack(pop)


void meThreadSetName(uint32_t dwThreadID, const char* threadName)
{
	#if defined(TRACY_ENABLE)
    if (tracy::IsProfilerStarted())
    {
        tracy::SetThreadName(threadName);
    }
	#else
	THREADNAME_INFO info;
	info.dwType = 0x1000;
	info.szName = threadName;
	info.dwThreadID = dwThreadID;
	info.dwFlags = 0;
	__try
	{
		RaiseException( MS_VC_EXCEPTION, 0, sizeof(info)/sizeof(ULONG_PTR), (ULONG_PTR*)&info );
	}
	__except(EXCEPTION_EXECUTE_HANDLER)
	{
	}
	#endif
}
void meThreadSetName(const char* threadName)
{
    meThreadSetName(GetCurrentThreadId(),threadName);
}

void meThreadSleep(u32 milliseconds)
{
	Sleep(milliseconds);
}

#elif defined(__linux__)
#include <sys/prctl.h>
void SetThreadName( const char* threadName)
{
	prctl(PR_SET_NAME,threadName,0,0,0);
}

void meThreadSleep(u32 milliseconds)
{
	UNIMPLEMENTED();
}

#else
#error Unsupported thread platform
#endif
