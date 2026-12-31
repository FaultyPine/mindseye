#include "core/me_profile.h"

#include "me_thread.h"
#include "platform/me_os.h"
#include "core/me_defines.h"

bool meMainThreadNameSystem::Init(EngineContext*)
{
    meThreadSetName("Engine Main Thread");
    return true;
}

#ifdef _WIN32
//#include <windows.h> // pch
#include <processthreadsapi.h>
#include <windows.h>

HRESULT SetThreadName(DWORD threadId, const char* threadName)
{
    if (!threadName) return E_INVALIDARG;
    HANDLE thread = OpenThread(THREAD_SET_LIMITED_INFORMATION, FALSE, threadId);
    if (!thread)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    constexpr u32 bufLen = 256;
    wchar_t wideThreadName[bufLen];
    CStringToWide(threadName, wideThreadName, bufLen);
    HRESULT hr = SetThreadDescription(thread, wideThreadName);
    CloseHandle(thread);
    return hr;
}

void meThreadSetName(uint32_t dwThreadID, const char* threadName)
{
	#if defined(TRACY_ENABLE)
    if (tracy::IsProfilerStarted())
    {
        tracy::SetThreadName(threadName);
    }
	#endif
    SetThreadName(dwThreadID, threadName);
}

void meThreadSetName(const char* threadName)
{
    meThreadSetName(GetCurrentThreadId() ,threadName);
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
