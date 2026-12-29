#pragma once


struct EngineContext;

struct meMainThreadNameSystem
{
    bool Init(EngineContext* engine);
};

void meThreadSleep(u32 milliseconds);
void meThreadSetName(const char* threadName);
void meThreadSetName(uint32_t dwThreadID, const char* threadName);
