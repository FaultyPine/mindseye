# mindseye


## Building

Must be on windows.
run `build.bat`


### Engine notes
- libclang reflection prebuild step
- asset system (built on reflection data)
- compile-time code execution/generation (see me_compile_run_smoke_test.h)

Serialization:
I initially was trying to support both text and binary asset serialization so assets could be textual for VCS and compiled to binary for runtime.
Benefits of text: data is greppable, diffs/merging, somewhat human (and bot) readable at a glance.
These advantages make sense, but im one person and sticking to binary ser makes things very simple. This is something for the future.
Note: assets are currently a single binary file. I considered the typical metadata/N payload files split, but that I feel like there's a better way.
So currently, assets are a single binary file, with metadata at front and payload data at the "back" of the binary.
One advantage to splitting metadata/payload content for an asset is you can deduplicate the payload content across assets with the same payloads.
But i feel like that's solving a simple problem with a complex solution. Instead, with this engine, you'd just make multiple asset types, and have one asset refer to another.
Example: multiple sound assets want to refer to the same sound payload data. Just have a "sound" asset type with the metadata, that refers to another asset type "sound media" which contains the real bytes.
Then there's no "bulk data" versus "metadata", it's all just assets. We can of course build on top of that, to do things like selectively loading parts of an asset's content for i.e. mip streaming



### Current focus
- config editing (engine config, project config)
- BOOKMARK: we quickly run out of engineArena memory. Importing ABeautifulGame.gltf, then trying to load it repros
  - ArenaAlloc tries to grow by its original capacity which exceeds the root arena's remaining space and triggers fatal assert
  - underlying problem is texture payloads use engineArena, which is never cleared
  - changing scenes clears engineSceneAllocator
- better entity/transform support for gltf imports (VirtualCity)
  - most important part is parent/child entity transform hierarchy
============================

### Roadmap
asset system:
  - add a mePayloadField<T> type that wraps some other data, and optionally has a filled in way to resolve payload bytes from an external file. I.E. a texture's pixel data could be represented as the mePayloadField<meGPUBuffer>, which *could* embed the pixel data, or could point elsewhere.
    - i.e. want to switch from binary assets being entirely self-contained/embedded, to being able to have something like Brick.png, and our Brick.tex.masset has just the metadata. Or World.gltf next to World.scn.masset which has the metadata, and the gltf contains the vertex/whatever data we pull from in the editor.
  - isset fields populated in binary serialization
      - then template asset inheritance works in binary ser mode too
- console command system - use CompileRun to codegen function<->console command bindings (also use for cmdline args handlers?)
- ECS
    - Assets could be entities too! It sounds like that was the case in the original Theif engine
- scene graph
- renderer
- reflector should use std lib, so changes to my stuff dont require a rebuild
- engine-wide savestates
	- user can only "request" a save, that gets serviced at a fixed point after the frame (can't save in middle of frame)
	- stuff that needs to be saved/delt with:
		- mem (arenas and such)
		- engine ctx/systems 
		- resource pools

		- all of those ^ have their data in the main engine arenas

		- renderer
			- will be stateless. Each frames input structure is traversed, and resources are loaded lazily if they aren't already loaded.
				it is up to each resource system to implement an lru cache and define purge behavior
		- OS stuff
            - files:
                - virtualize
                    - another level of indirection in the os layer. "file handles" that the engine uses aren't actual file handles (virtual).
                    from savestate -> current point in time, all those opened file handles are known, and are wiped out when we restore a savestate
                    then when we read from that virtual file handle again (or maybe a lazy check on all file operations), we re-open the file from the cached path
            - threads:
                - Disallow one-off threads. Only threadpool threads allowed. savestates are always "requested" and will be serviced when threadpool is done with all current work
            - mappings (shared mem, etc)
                - same as files maybe? Have a engine structure we use instead of the raw os primitives (which i would've done anyway) which always does a lazy "am i valid" check on all operations and can reinitialize from some cached metadata about the mapping
            - graphics: all handled by "stateless" renderer, rendering-related memory should not be included in regular savestate stuff
- log spam filter. Silence duplicate logs past ~3 consecutive dupes, and every 3 seconds print the number of consecutive duplicate logs we've silenced and reset the count.
				
					


- game/engine hot reloading
    - engine should load <user dll>-X.dll
    - reload = compile <user dll>.dll -> rename to <user dll>-(X+1).dll -> tell engine -> engine increments hot-reload count (X) and loads the new <user dll>-X.dll
    - with below savestate memory trick, don't need to do any pointer fixup or anything
- savestates:
    - Pass a single GameMemory* to user app. Internally that's just a memory-mapped file at a fixed VA.
        - investigate how to create a huge "virtual" memory-mapped file. I.E. 50gb virtual mapping, but we only use some, and only that used first portion is committed
    - all allocators sub-allocate from that one
    - maybe *everything* in the engine is serializable, so we can write the entire state of the engine to disk and load it back up again
- enforce user dll can't use system allocator, enforce user dll can't use any static memory... all memory must be sourced from the engine.
    - back this with a static analyzer? runtime analyzer on the loaded user module?
-Relative data structures?
	- {((s64)&this) - (s64)this } pointer trick
	- https://jorenjoestar.github.io/post/serialization_for_games/


- general purpose allocators
	- string allocator
	- mimalloc as "default" allocator
- Entity/Object model
	- mostly ecs, but
		- entities are objects with a transform, a list of entity components, and a list of entity systems that can act on those components
			components themselves cannot interact with other components
			systems cannot interact with other systems
			there's also world systems that can act on all components in a scene 
- Implement Relational mappers
	- OneToMany, OneToOne (normal stdmap), ManyToOne, ManyToMany
- render basic example scene
    - Dead simple blinnphong. Not trying to flesh anything out yet. Future - lightmapping, GDR, meshlets & mesh shaders
- code, asset, shader hot reloading
- gamepad input 
- using blender as the editor - exporting to my format
- UI (Clay?)
- physics (Box3d)
- audio

## R&R

Idea is to make this an engine that supports, as a first class citizen,
a full record-and-replay (r&r) feature. This means complete determinism throughout the engine
and all engine features will be built with this feature in mind. 

*Assets*: 
seperated into read-only and writable to support r&r. Readonly assets are "deterministic". Writable assets would need special functionality to be properly rolled back and re-written to during resimulation.
Could also use a heavy-handed approach where writing to assets is fully disallowed during regular application loops. Writes to assets would need special consideration from the recording/replaying systems
Further thought:
for simplicity, don't distinguish rw/ro. All disk reads are copied into the event log, and during replay we just give you a pointer to the mapped file content in that event log. all "file" operations/storage is owned by the engine, so it could do this abstraction. 
For perf - weird idea: engine creates 2 mappings on the file - one for the engine/user to start using which is COW. Another for the engine to copy into the event log which is readonly. Once engine copies it, readonly mapping goes away, and we atomically replace the COW mapped pointer with a regular writable pointer to the file, and (syncro) copy the content of the COW mapped pointer into the actual file. That way, the engine can do the event log file copy "for free" without blocking the rest of the engine.

*Rendering*: 
Takes in a readonly gamestate and passes it to the user's rendering system.
A required feature of a renderer in this engine is to be *stateless*. 
Meaning it can take in any arbitrary gamestate and render it. Cannot rely on previous frames and any
initialization of things like gpu memory and whatnot must be done lazily, and with proper consideration
to support, for instance, rendering frame X, then rendering frame X+20, then frame X-20.
- "closed form" particle system: Particles are "stateless". can all be computed by a random seed & time value
	- I.E. instead of pos + velocity = ^pos      pos = start_pos + abs(sin(seed + time)) or similar. 
		doesn't have to be "simple", these can become complex physics equations that respect gravity and collisions and all that
		point is the particle state is recalculated *from scratch* every frame
		this way, particles don't need to be recorded at all. Braid does this.

*Game Simulation*:
A purposely single-threaded simulation to ensure determinism?
Potentially could allow users to do whatever they want with threads, but at their own risk of "moment-to-moment debugging" desyncs in replays from any race conditions. though this might be good, since if multiple runs of the same replay desync we know there's a race condition


Stretch goal: "reversible" physics/simulation?
- idea: imagine a simple gear spinning clockwise. This "physics simulation" is very simple, just rotating the object by some amount in a certain direction
    this is a "reversible" simulation - in that it is very easy to imagine just inverting the direction of the rotation to simulate backwards.
    Could this concept be extrapolated to more complex senarios? Large parts of a given game/physics/etc simulation may be deterministic. For those parts,
    making it "reversible" would mean creating equivalent logic to simulate backward. Since many simulations end up inevitably doing "destructive" operations,
    that is an operation that fully overwrites some state that cannot be derived from future states, non-deterministic events would need to be recorded during forward simulation, and used while doing backward simulation. 
    I think doing this "reversible" thing is probably way more trouble than it's worth. Lots of extra implementation/maintenence
    Doing snapshots/deltas with compression in the replay log is probably way more robust.


### Extra stuff i want to look into
- procedural animation combined with flocking
    - imagining a swarm of small "feather" meshes all combining like a pointcloud to create a procedurally animated huge hawk boss
    - https://youtu.be/hCQCP-5g5bo?si=Eufg0dVjp3XeLQaw&t=716
- https://gpuopen.com/learn/mesh_shaders/mesh_shaders-procedural_grass_rendering/
- meshlet compression (research said up to 60% savings from normal mesh storage holy crap)
https://github.com/google/draco - mesh compression
https://github.com/KhronosGroup/KTX-Software - texture compression
- implicit surfaces/metaballs
	- combined with modern amplification/mesh shaders, this could be really interesting for rendering?
		- ^ would basically be marching cubes on the GPU
