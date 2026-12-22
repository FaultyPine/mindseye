#pragma once

// binary serialization. The same DoState(wrap) code path handles
// save, load, measure, and verify by switching the mode on the wrap object.
// inspired by Dolphin Emulator's PointerWrap

// Measure: walk the data and count how many bytes are needed
// Write: copy data to output buffer
// Read: copy data from input buffer back into the struct
// Verify: compare expected data against bytes in a buffer
// For writing, we first does a 'Measure' pass to figure out how much to allocate, then 'Write' into that allocated buffer
//
// If someone happens to write asymmetric serialization code using this, it is detected
// and the meChunker is switched to (harmless) 'Measure' mode. If we're in measure mode at the end
// of read/write call, we know we've had an error and can return an error to the caller.
//
// A 'marker" is a hash cookie - if it doesn't match on read, same thing as above happens to indicate failure

#include "core/me_defines.h"
#include "core/me_memory.h"
#include "core/me_core.h"
#include "core/containers/me_span.h"
#include "core/me_string.h"

#include <type_traits>

bool meChunkerTests();

struct meChunker
{
    enum class Pass : u8 { Write, Read, Measure, Verify };
    meChunker(Pass pass, meSpan data = {})
        : m_pass(pass), m_initialPass(pass), m_data(data) {}

    bool IsValid() const { return m_pass == m_initialPass; }

    meChunker(const meChunker&) = delete;
    meChunker& operator=(const meChunker&) = delete;

    bool IsReadMode() const;
    bool IsWriteMode() const;
    bool IsMeasureMode() const;
    bool IsVerifyMode() const;
    void SetMeasureMode();
    u64 BytesProcessed() const { return m_offset; }
    u64 Remaining() const { return m_offset < m_data.size ? m_data.size - m_offset : 0; }

    template<typename T>
    requires (std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>)
    void Do(T& x) { DoBinaryVoid(&x, sizeof(x)); }

    template<typename T>
    requires std::is_trivially_copyable_v<T>
    void DoArray(T* arr, u32 count)
    {
        DoBinaryVoid(arr, count * sizeof(T));
    }

    template<typename T, u32 N>
    void DoArray(T (&arr)[N]) { DoArray(arr, N); }

    // Size stored as u32 prefix
    // read allocator provided means we make a copy of the data into the chunker
    // nullptr read allocator means we won't "own" the memory, which gives us a non-owning span
    void DoBytes(meSpan& span, meAllocator* readAllocator = nullptr);

    // Stores ptr as a byte offset from base. Reconstructs on load.
    template<typename T>
    void DoPointerOffset(T*& ptr, const void* base)
    {
        s64 offset = ptr ? (s64)((const u8*)ptr - (const u8*)base) : -1;
        Do(offset);
        if (IsReadMode())
            ptr = (offset >= 0) ? (T*)((const u8*)base + offset) : nullptr;
    }

    template<u32 N>
    void DoMarker(const char (&tag)[N])
    {
        u32 cookie = HashBytes((u8*)tag, N);
        Do(cookie);
        if (IsReadMode() && cookie != HashBytes((u8*)tag, N))
        {
            ME_ASSERT(!"meChunker: marker mismatch");
            SetMeasureMode();
        }
    }

    void DoString(String& str, meAllocator* readAllocator = nullptr);

private:
    void DoBinaryVoid(void* data, u64 size);

    Pass m_pass;
    Pass m_initialPass;
    meSpan m_data;
    u64 m_offset = 0;
};
