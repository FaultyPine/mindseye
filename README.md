# mindseye


## Building

Must be on windows.
run `build.bat`


### Engine notes
- libclang reflection prebuild step
- asset system (built on reflection data)
- compile-time code execution/generation (see me_compile_run_smoke_test.h)

#### Serialization:
I initially was trying to support both text and binary asset serialization so assets could be textual for VCS and compiled to binary for runtime.
Benefits of text: data is greppable, diffs/merging, somewhat human (and bot) readable at a glance.
These advantages make sense, but im one person and sticking to binary ser makes things very simple. This is something for the future.
Note: assets are currently a single binary file. I considered the typical metadata/N payload files split, but that I feel like there's a better way.
So currently, assets are a single binary file, with metadata at front and payload data at the "back" of the binary.
One advantage to splitting metadata/payload content for an asset is you can deduplicate the payload content across assets with the same payloads.
But i feel like that's solving a simple problem with a complex solution. Instead, with this engine, you'd just make multiple asset types, and have one asset refer to another.
Example: multiple sound assets want to refer to the same sound payload data. Just have a "sound" asset type with the metadata, that refers to another asset type "sound media" which contains the real bytes.
Then there's no "bulk data" versus "metadata", it's all just assets. We can of course build on top of that, to do things like selectively loading parts of an asset's content for i.e. mip streaming


#### Entities:

uses EnTT
an entity is just the entt handle/registry pair (entt::basic_handle)
but there are 2 "kinds" of entities right now
Serialized/template asset entities are serialized as mindseye assets, and are what you edit in the editor
a Scene is made up of a list of references to these asset entities
When a scene is loaded, those entity assets are instantiated (copied) into "live" entities in the scene registry (live entities always have a reference to their originating asset entity via EntityTemplateSource)
Those "live" entities live in a registry that the active meScene owns. Simulation happens on those entities each frame.
The renderer each frame goes through all the live scene entities (only the components relevant for rendering, see RenderComponents), and copies them into a registry owned by the renderer. It then renders from that renderer-owned registry copy

So, there are 3 registries that dicatate the life of an entity:
- "template" registry. Serialized entity assets that are generally readonly (modified only by editor saving)
- ^ are instantiated into the "live" meScene-owned registry. Used for simulation
- ^ are copied into the renderer-owned render registry after simulation


### Current focus
- better entity/transform support for gltf imports (VirtualCity)
  - most important part is parent/child entity transform hierarchy
  - creating formal Systems concept, with registry for game world and one for assets
    - all engine systems should eventually become "meSystem"s. They don't need to use ECS, it just allows them to opt into init-time explicit dependencies (therefore multithreaded init), and ticks (again with explicit dependencies)
    - start with meTransform and BoundingBox being components and a new meHierarchy component that has firstChild/nextSibling/parent entity refs, and make the first actual system meTransformSystem work with those 
    - BOOKMARK: need to rewrite existing meEntity. 
      - im thinking a type that has a meEntityHandle (or inherits from it), and 
        specifies custom serialization stuff. When we write, we write a list of the components first, then iterate the components on the entity and find ones with reflection info and serialize those, same for deser and equality and deepcopy and all that.

    - ECS TODO: entt storage mixin, that calls a validation function on every component access/modify function. We use our storage mixin in the registry, then create permissions bitsets for ro/rw, and set those based on the Systems declared dependencies before a system is about to init or tick
============================

### Roadmap
asset system:
  - add a mePayloadField<T> type that wraps some other data, and optionally has a filled in way to resolve payload bytes from an external file. I.E. a texture's pixel data could be represented as the mePayloadField<meGPUBuffer>, which *could* embed the pixel data, or could point elsewhere.
    - i.e. want to switch from binary assets being entirely self-contained/embedded, to being able to have something like Brick.png, and our Brick.tex.masset has just the metadata. Or World.gltf next to World.scn.masset which has the metadata, and the gltf contains the vertex/whatever data we pull from in the editor.
  - isset fields populated in binary serialization
      - then template asset inheritance works in binary ser mode too
- console command system - use CompileRun to codegen function<->console command bindings (also use for cmdline args handlers?)
- log spam filter. Silence duplicate logs past ~3 consecutive dupes, and every 3 seconds print the number of consecutive duplicate logs we've silenced and reset the count.
- ECS
    - Assets could be entities too! It sounds like that was the case in the original Theif engine
- scene graph
- renderer
- reflector should use std lib, so changes to my stuff dont require a rebuild
- engine-wide savestates (in non shipping builds)
	- user can only "request" a save, that gets serviced at a fixed point after the frame (can't save in middle of frame)
	- we disable aslr in non-shipping builds, so just write the entire big mem reservation we make on engine boot to disk
  	- then the only considerations are 
      - handling OS handles (files, threads, sockets, whatever)
      - handling function pointers, since hot reloading a dll might put it at a different spot. (same problem with loading a savestate from a prev engine run)
		- OS stuff
            - files:
                - virtualize
                    - another level of indirection in the os layer. "file handles" that the engine uses aren't actual file handles (virtual).
                    from savestate -> current point in time, all those opened file handles are known, and are wiped out when we restore a savestate
                    then when we read from that virtual file handle again (or maybe a lazy check on all file operations), we re-open the file from the cached path
                - we store the virtual mappings outside the regular engine memory reservation
            - threads:
                - Disallow one-off threads. Only threadpool threads allowed. savestates are always "requested" and will be serviced when threadpool is done with all current work
                - somehow store the thread handles outside regular engine memory reservation
            - mappings (shared mem, etc)
                - same as files maybe? Have a engine structure we use instead of the raw os primitives (which i would've done anyway) which always does a lazy "am i valid" check on all operations and can reinitialize from some cached metadata about the mapping
    - graphics: 
      - all handled by "stateless" renderer, rendering-related memory should not be included in regular savestate stuff
      - remove public renderer apis for uploading textures/shaders/meshes/etc.
      - instead of meGPUBuffer storing the gpu handle, we have each gpu buffer type (textures, vertexes, indices, shaders, etc) be represented by what properties it takes to create them. We store those in the engine, then the renderer system is in charge of crawling through those and lazily ensuring those are resident and ready. That way, no matter what input the engine gives the renderer, only the renderer is in charge of maintaining residency for gpu-related resources.
        - "lazy gpu cache". The main renderer code would have something like renderer->Resolve(someMeTexture) -> which becomes a bgfx texture handle
      - NOTE: maybe I could generalize the above concept "lazy resolver/cache" into something that works for OS handles & assets too... 

				
					

- game/engine hot reloading
  - enforce user dll can't use system allocator, enforce user dll can't use any static memory (add a "pass" to the reflector to check for this???)... all memory must be sourced from the engine.
    - back this with a static analyzer? runtime analyzer on the loaded user module?
    - Code reloading: supported generally by existing dll swap infra. 
      - Will not work when also using savestates, unless you have a Live++ license.
        - if you do, we integrate live++ into the engine, and request code reloads through that which handles the hard parts. With that, we can support code reloading in combo with engine snapshots
-Relative data structures
	- {((s64)&this) - (s64)this } pointer trick
	- https://jorenjoestar.github.io/post/serialization_for_games/


- Entity/Object model
	- mostly ecs, but
		- entities are objects with a transform, a list of entity components, and a list of entity systems that can act on those components
			components themselves cannot interact with other components
			systems cannot interact with other systems
			there's also world systems that can act on all components in a scene 
- Implement Relational mappers
	- OneToMany, OneToOne (normal stdmap), ManyToOne, ManyToMany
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
