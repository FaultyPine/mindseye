#pragma once

#include "me_defines.h"
#include "me_memory.h"

#define ArenaAllocType(arena, type, num) ((type*)ArenaAlloc(arena, sizeof(type) * num))

struct alignas(16) ArenaChunk
{
    Allocation memory;
    size_t offset = 0;
    ArenaChunk* previous = nullptr;
};

// TODO: make this threadsafe.
struct Arena : public meAllocator
{
    ArenaChunk first;
    ArenaChunk* overflow = nullptr;
    meAllocator* backingAllocator = nullptr;
    u64 pendingCapacity = 0;

    MEAPI Arena(u64 size = MEGABYTES_BYTES(1), const char* name = nullptr, meAllocator* backingAllocator = nullptr);

    MEAPI Allocation meAlloc(u64 size) override;
    MEAPI void meFree(void* allocation) override;
    MEAPI void meClear(bool deleteMemory = false) override;
};

// Specifically for thread-local scratch memory
struct ArenaTLScratch : public Arena
{
    using Arena::Arena;
    ~ArenaTLScratch();
	ArenaTLScratch(const ArenaTLScratch& other) = delete; // copy
	ArenaTLScratch& operator=(const ArenaTLScratch& other) = delete; // copy assignment
};

MEAPI Arena ArenaInit(
	size_t arenaSize,
	const char* name = nullptr,
	meAllocator* backingAllocator = nullptr);
MEAPI void ArenaInit(
	Arena& a,
	size_t arenaSize,
	const char* name = nullptr,
	meAllocator* backingAllocator = nullptr);
MEAPI void ArenaInitFromMemory(Arena& a, void* mem, size_t size, const char* name = nullptr);
MEAPI void* ArenaAlloc(Arena* arena, size_t allocSize);
MEAPI void ArenaClear(Arena* arena);
MEAPI void ArenaFreeAll(Arena* arena);
MEAPI const char* ArenaGetName(Arena* arena);
inline u64 ArenaGetFreeSpace(Arena* arena)
{
    if (arena->pendingCapacity)
    {
        return arena->pendingCapacity;
    }
    ArenaChunk* chunk = arena->overflow ? arena->overflow : &arena->first;
    return chunk->memory.size - chunk->offset;
}

void TestArenaOverflow();
