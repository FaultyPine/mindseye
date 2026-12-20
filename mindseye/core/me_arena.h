#pragma once

#include "me_defines.h"
#include "me_memory.h"

#define ArenaAllocType(arena, type, num) ((type*)ArenaAlloc(arena, sizeof(type) * num))
#define ARENA_MAX_NAME_LEN 30

// TODO: make this chained & threadsafe.
// Actually. Don't make this chained. Just do an OS virtual mem reserve of 1gb.
// Nearly all systems reserve ~48 bits for pointers
// which represents 262,144GB. >200k arenas is way way more than enough...
struct Arena : public meAllocator
{
    unsigned char* backing_mem = 0;
    size_t backing_mem_size = 0;
    size_t offset = 0;
    size_t prev_offset = 0;
    meAllocator* backingAllocator = nullptr;
    Arena* next = nullptr;

	Arena() = default;
	Arena(u64 size, const char* name, meAllocator* backingAllocator = nullptr);

    MEAPI Allocation meAlloc(u64 size) override;
    MEAPI void meFree(void* allocation) override;
    MEAPI void meClear(bool deleteMemory = false) override;
};

// Specifically for thread-local scratch memory
struct ArenaTLScratch : public Arena
{
	ArenaTLScratch() = default;
	ArenaTLScratch(const ArenaTLScratch& other) = delete; // copy
	ArenaTLScratch& operator=(const ArenaTLScratch& other) = delete; // copy assignment

	MEAPI void meClear(bool deleteMemory = false) override;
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
inline u64 ArenaGetFreeSpace(Arena* arena) { return arena->backing_mem_size - arena->offset; }


void TestArenaOverflow();
