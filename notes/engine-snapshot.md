"engine snapshots" should be a first-class feature of this engine
being able to save the state of not just the game but also the engine is difficult, but I think it would be super valuable.

Blockers:
- OS handles living in normal memory. 
  open file -> take snapshot -> close file -> restore snapshot would break.
    have dedicated non-savable memory for those sorts of persistent pieces of data
    because we have control, we could just use a wrapper type. But could make it opaque via hooking the os functions we care about and returning virtual handles from there.
      I think a good way to handle this could be to split the EngineContext into 2 structs. A persistent EngineRuntime that stores data we do NOT want to rollback, and maybe is stored in static mem. And that has a pointer to the real EngineContext that has all the global state that does get saved. Then an OSFileReference could just be the path of a file and we drop the handle. And OSFileReference looks up into the EngineRuntime in a map of file name hash -> file handle which can get re-opened lazily.
- allocator internals
  mimalloc's internal bookkeeping structures need to get saved. I believe we can access those without much trouble, it just is a necessary extra piece of work. "mimalloc/heap/page-map.h" has mi_page_map, mi_page_map_index, mi_page_map_at that i think gets us what we need to save/restore it.
- synchronization
  need to save at a point where we know we've flushed and synced all the other threads. Need to flush bgfx and drain all worker task queues, including quill logger thread. Some googling reveals that calling bgfx::frame(BGFX_FRAME_FLUSH) TWICE should be sufficient to flush bgfx
- threadlocal state
  the threadlocal scratch allocators currently live in threadlocal state, they should be included in the main memory. Only their "index" into a list of scratch arenas should be threadlocal. 
- properly stateless renderer
  currently, the renderer is not stateless. We need a lazy-evaluation layer that takes in the scene content, and resolves all cpu data into correct gpu handles/uploads resources as necessary. Only the renderer should be able to own gpu handles. So in practice this would mean meGPUBuffer should drop the gpu handle, and the renderer backend is what owns those. In a mesh asset, instead of storing the gpu handle, we store the info we need to construct that handle. The renderer is responsible for creating that resource, caching it, purging it as necessary.
- filesystem content
  changing on-disk content would need consideration. File modifications might need to get recorded.
  OR, honestly a very reasonable solution is to disallow filesystem modification while a savestate is "active"
  That would just mean you can't save modifications to assets after saving state. But you could still make in-memory modifications. And we could still allow purely-additive operations like writing compiled assets to cache.
  I think it's reasonable to ignore this blocker for V1
