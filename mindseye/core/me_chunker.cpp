#include "core/me_chunker.h"
#include "core/me_memory.h"
STATIC_ASSERT(sizeof(bool) == 1, "meChunker: unexpected bool size");

bool meChunker::IsReadMode() const
{
    return m_pass == Pass::Read;
}

bool meChunker::IsWriteMode() const
{
    return m_pass == Pass::Write;
}

bool meChunker::IsMeasureMode() const
{
    return m_pass == Pass::Measure;
}

bool meChunker::IsVerifyMode() const
{
    return m_pass == Pass::Verify;
}

void meChunker::SetMeasureMode()
{
    m_pass = Pass::Measure;
}

void meChunker::DoBinaryVoid(void* data, u64 size)
{
    if (!IsMeasureMode() && size > Remaining())
    {
        SetMeasureMode();
    }

    switch (m_pass)
    {
        case Pass::Write:   ME_MEMCPY(m_data.data + m_offset, data, size); break;
        case Pass::Read:    ME_MEMCPY(data, m_data.data + m_offset, size); break;
        case Pass::Measure: break;
        case Pass::Verify:  ME_ASSERT(ME_MEMCMP(data, m_data.data + m_offset, size) == 0); break;
    }

    m_offset += size;
}

void meChunker::DoBytes(meSpan& span, meAllocator* readAllocator)
{
    u32 size = (u32)span.size;
    Do(size);
    if (IsReadMode())
    {
        if (size > Remaining())
        {
            SetMeasureMode();
            return;
        }
        if (readAllocator != nullptr)
        {
            span = size ? meSpan(MEALLOC(readAllocator, size)) : meSpan{};
        }
        else
        {
            // no read allocator - at the time of writing - indicates that we wont be "owning" the data.
            // so just return a non-owning span on it (avoids a copy)
            span = m_data.Subspan(m_offset, size);
            m_offset += size;
            return;
        }
    }
    DoBinaryVoid(span.data, size);
}

void meChunker::DoString(String& str, meAllocator* readAllocator)
{
    u32 len = (u32)str.len;
    Do(len);
    if (IsReadMode())
    {
        if (len > Remaining())
        {
            SetMeasureMode();
            return;
        }
        ME_ASSERT(readAllocator);
        str = len ? String(StringView(m_data.data + m_offset, len), readAllocator) : String();
        m_offset += len;
    }
    else if (len)
    {
        DoArray(str.data, len);
    }
}

namespace
{
    struct _SmokeState { u32 a; f32 b; bool c; s64 d; };

    static void _DoSmokeState(_SmokeState& s, meChunker& w)
    {
        w.Do(s.a); w.Do(s.b); w.Do(s.c); w.Do(s.d);
        w.DoMarker("SmokeState");
    }
}

bool meChunkerTests()
{
    _SmokeState original = { 0xDEADBEEF, 3.14f, true, -1234567890LL };
    _SmokeState restored = {};

    meChunker measure(meChunker::Pass::Measure);
    _DoSmokeState(original, measure);
    u64 needed = measure.BytesProcessed();
    ME_ASSERT(needed > 0);

    meOwningSpan blob = MEALLOC(GetDefaultAllocator(), needed);
    meChunker write(meChunker::Pass::Write, blob);
    _DoSmokeState(original, write);
    ME_ASSERT(write.IsWriteMode());
    ME_ASSERT(write.BytesProcessed() == needed);

    meChunker read(meChunker::Pass::Read, blob);
    _DoSmokeState(restored, read);
    ME_ASSERT(read.IsReadMode());
    ME_ASSERT(restored.a == original.a && restored.b == original.b
           && restored.c == original.c && restored.d == original.d);

    meChunker verify(meChunker::Pass::Verify, blob);
    _DoSmokeState(original, verify);
    ME_ASSERT(verify.IsVerifyMode());

    MEFREE(GetDefaultAllocator(), blob.data);
    return true;
}
