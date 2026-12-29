#include "core/me_log.h"
#include "core/me_app.h"
#include "core/me_profile.h"
#include "core/me_memory.h"

#include "bgfx_backend.h"


#include "scene/me_scene.h"
#include "render/me_mesh.h"
#include "render/me_material.h"
#include "render/me_texture.h"
#include "core/me_string.h"
#include "scene/me_entity.h"
#include "core/me_scope_exit.h"
#include "core/containers/me_span.h"

#include "external/cgltf.h"
#include "tracy/TracyC.h"

#include "bgfx/bgfx/include/bgfx/bgfx.h"
#include "bgfx/bx/include/bx/bx.h"
#include <bx/allocator.h>

#include "external/bgfx/bgfx/examples/common/imgui/imgui.h"
#include "external/imgui/backends/imgui_impl_win32.h"
#include "external/bgfx/bgfx/examples/common/debugdraw/debugdraw.h"

// ---- shaders
#include "shaders/generated/main_lit_fs.sc.h"
#include "shaders/generated/main_lit_vs.sc.h"

ME_DEFINE_LOG_CATEGORY(Bgfx);
// -------------

void OnWindowResize(int width, int height)
{
    bgfx::reset(width, height);
    bgfx::setViewRect(0, 0, 0, width, height);
}

#if defined(TRACY_ENABLE)

static u32 BgfxAbgrToTracyRgb(u32 abgr)
{
	u32 r = (abgr >> 0) & 0xff;
	u32 g = (abgr >> 8) & 0xff;
	u32 b = (abgr >> 16) & 0xff;
	return (r << 16) | (g << 8) | b;
}

struct BgfxTracyZoneStack
{
	static constexpr u32 MAX_DEPTH = 128;

	TracyCZoneCtx zones[MAX_DEPTH] = {};
	u32 count = 0;
};

thread_local BgfxTracyZoneStack g_bgfxTracyZoneStack;

static const ___tracy_source_location_data g_bgfxTracySourceLocation =
{
	"bgfx",
	"bgfx",
	"bgfx",
	0,
	0
};

static void BgfxTracyProfilerBegin(const char* name, u32 abgr)
{
	BgfxTracyZoneStack& stack = g_bgfxTracyZoneStack;
    if (!tracy::IsProfilerStarted())
    {
        return;
    }
	if (stack.count >= BgfxTracyZoneStack::MAX_DEPTH)
	{
		return;
	}

	const char* zoneName = name ? name : "bgfx";
	TracyCZoneCtx zone = ___tracy_emit_zone_begin(&g_bgfxTracySourceLocation, true);
	___tracy_emit_zone_name(zone, zoneName, strlen(zoneName));
	___tracy_emit_zone_color(zone, BgfxAbgrToTracyRgb(abgr));
	stack.zones[stack.count++] = zone;
}

static void BgfxTracyProfilerEnd()
{
	BgfxTracyZoneStack& stack = g_bgfxTracyZoneStack;
	if (stack.count == 0)
	{
		return;
	}

	TracyCZoneCtx zone = stack.zones[--stack.count];
	___tracy_emit_zone_end(zone);
}

#endif


struct BgfxCallback : public bgfx::CallbackI
{
	virtual ~BgfxCallback()
	{
	}

	virtual void fatal(const char* _filePath, uint16_t _line, bgfx::Fatal::Enum _code, const char* _str) override
	{
		BX_UNUSED(_filePath, _line);

		// Something unexpected happened, inform user and bail out.
		bx::debugPrintf("Fatal error: 0x%08x: %s\n", _code, _str);
		ME_ASSERT(false);
		// Must terminate, continuing will cause crash anyway.
		abort();
	}

	virtual void traceVargs(const char* _filePath, uint16_t _line, const char* _format, va_list _argList) override
	{
        if (GetEngineCtx()->renderer->rendererLoggingEnabled)
        {
            bx::debugPrintf("%s (%d): ", _filePath, _line);
            bx::debugPrintfVargs(_format, _argList);
        }
	}

	virtual void profilerBegin(const char* _name, uint32_t _abgr, const char* _filePath, uint16_t _line) override
	{
#if defined(TRACY_ENABLE)
		BgfxTracyProfilerBegin(_name, _abgr);
		UNUSED(_filePath);
		UNUSED(_line);
#else
		UNUSED(_name);
		UNUSED(_abgr);
		UNUSED(_filePath);
		UNUSED(_line);
#endif
	}

	virtual void profilerBeginLiteral(const char* _name, uint32_t _abgr, const char* _filePath, uint16_t _line) override
	{
#if defined(TRACY_ENABLE)
		BgfxTracyProfilerBegin(_name, _abgr);
		UNUSED(_filePath);
		UNUSED(_line);
#else
		UNUSED(_name);
		UNUSED(_abgr);
		UNUSED(_filePath);
		UNUSED(_line);
#endif
	}

	virtual void profilerEnd() override
	{
#if defined(TRACY_ENABLE)
		BgfxTracyProfilerEnd();
#endif
	}

	virtual uint32_t cacheReadSize(uint64_t _id) override
	{
        return 0;
	}

	virtual bool cacheRead(uint64_t _id, void* _data, uint32_t _size) override
	{
        return false;
	}

	virtual void cacheWrite(uint64_t _id, const void* _data, uint32_t _size) override
	{
	}

	virtual void screenShot(const char* _filePath, uint32_t _width, uint32_t _height, uint32_t _pitch, const void* _data, uint32_t /*_size*/, bool _yflip) override
	{
	}

	virtual void captureBegin(uint32_t _width, uint32_t _height, uint32_t /*_pitch*/, bgfx::TextureFormat::Enum /*_format*/, bool _yflip) override
	{
	}

	virtual void captureEnd() override
	{
	}

	virtual void captureFrame(const void* _data, uint32_t /*_size*/) override
	{
	}

};

struct BgfxAllocator : public bx::AllocatorI
{
    void* realloc(void* ptr, size_t size, size_t alignment, const char*, uint32_t) override
    {
        return meDefaultReallocAligned(ptr, size, alignment);
    }
};

bool BgfxRendererBackend::Initialize(EngineContext* engine)
{
    ME_PROFILE_FUNCTION();
    rendererPersistentAllocator = MENEW(&engine->engineArena, Arena, MEGABYTES_BYTES(1), "Renderer Persistent");
    rendererFrameArena = ArenaInit(MEGABYTES_BYTES(1), "Renderer Frame");
    // If multiple systems are trying to subscribe here, it's time to make this an actual event, rather than one fn ptr
    ME_ASSERT(!engine->osData->onResizeCB);
    bgfx::Init init;
    init.allocator = MENEW(rendererPersistentAllocator, BgfxAllocator);
    init.type = bgfx::RendererType::Vulkan;
    init.vendorId = BGFX_PCI_ID_NONE; // prioritize integrated? discrete? microsft/nvidia/amd adapter? None means do it automatically
    init.platformData.ndt = nullptr;
    init.platformData.nwh = engine->osData->hwnd; // bgfx renderer backend needs platform window handle, this is hardcoded to windows rn. If another platform is supported in the future, this'll throw a compiler error
    init.resolution.width = engine->osData->windowWidth;
    init.resolution.height = engine->osData->windowHeight;
    init.resolution.reset = BGFX_RESET_VSYNC;
    init.callback = MENEW(rendererPersistentAllocator, BgfxCallback);
    if (!bgfx::init(init))
    {
        LOG_ERROR(Bgfx, "Failed to initialize bgfx");
        return false;
    }
    engine->osData->onResizeCB = OnWindowResize;
    bgfx::setDebug(BGFX_DEBUG_TEXT);
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x443355FF, 1.0f, 0);
    bgfx::setViewRect(0, 0, 0, init.resolution.width, init.resolution.height);
    ddInit(init.allocator);
    imguiCreate(18.0f, init.allocator);
	ImGui_ImplWin32_Init(engine->osData->hwnd);
	ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
	bgfx::touch(0);
	bgfx::frame();
    return true;
}


static void DestroyMeshGPUResources(meMesh& mesh)
{
	if (mesh.vertBuffer.bufferHandle != U32_INVALID_ID)
	{
		bgfx::destroy(bgfx::VertexBufferHandle{ static_cast<u16>(mesh.vertBuffer.bufferHandle) });
		mesh.vertBuffer.bufferHandle = U32_INVALID_ID;
	}
	if (mesh.idxBuffer.bufferHandle != U32_INVALID_ID)
	{
		bgfx::destroy(bgfx::IndexBufferHandle{ static_cast<u16>(mesh.idxBuffer.bufferHandle) });
		mesh.idxBuffer.bufferHandle = U32_INVALID_ID;
	}
	if (mesh.normBuffer.bufferHandle != U32_INVALID_ID)
	{
		bgfx::destroy(bgfx::VertexBufferHandle{ static_cast<u16>(mesh.normBuffer.bufferHandle) });
		mesh.normBuffer.bufferHandle = U32_INVALID_ID;
	}
	if (mesh.texcoordBuffer.bufferHandle != U32_INVALID_ID)
	{
		bgfx::destroy(bgfx::VertexBufferHandle{ static_cast<u16>(mesh.texcoordBuffer.bufferHandle) });
		mesh.texcoordBuffer.bufferHandle = U32_INVALID_ID;
	}
}

static void DestroyTextureGPUResources(meTexture& tex)
{
	if (tex.buffer.bufferHandle != U32_INVALID_ID)
	{
		bgfx::destroy(bgfx::TextureHandle{ static_cast<u16>(tex.buffer.bufferHandle) });
		tex.buffer.bufferHandle = U32_INVALID_ID;
	}
	if (tex.sampler != U64_INVALID_ID)
	{
		bgfx::destroy(bgfx::UniformHandle{ static_cast<u16>(tex.sampler) });
		tex.sampler = U64_INVALID_ID;
	}
}

static void DestroyShaderGPUResources(meShader& shader)
{
	if (shader.program != 0)
	{
		bgfx::destroy(bgfx::ProgramHandle{ static_cast<u16>(shader.program) });
		shader.program = 0;
	}
	for (DynArray_Foreach(shader.uniformHandles, i))
	{
		meShaderUniform& uniform = shader.uniformHandles[i];
		if (uniform.handle != 0)
		{
			bgfx::destroy(bgfx::UniformHandle{ static_cast<u16>(uniform.handle) });
			uniform.handle = 0;
		}
	}
}

void BgfxRendererBackend::Teardown(EngineContext* engine)
{
    ME_PROFILE_FUNCTION();
	// Destroy all GPU resources from pools before shutting down bgfx
	{
		meMeshPool& meshPool = meMeshPoolGet();
		// NOTE: mesh badData is a copy of a pool entry (see meMeshInitialize),
		// so we skip it here to avoid double-destroying the same handles.
        for (auto& pool : meshPool.resourcePools)
            for (auto& slot : pool)
                DestroyMeshGPUResources(*slot.obj);
	}
	{
		meTexturePool& texPool = meTextureGetPool();
		DestroyTextureGPUResources(texPool.GetBadData());
        for (auto& pool : texPool.resourcePools)
            for (auto& slot : pool)
                DestroyTextureGPUResources(*slot.obj);
	}
	{
		meShaderPool& shaderPool = meShaderGetPool();
		DestroyShaderGPUResources(shaderPool.GetBadData());
        for (auto& pool : shaderPool.resourcePools)
            for (auto& slot : pool)
                DestroyShaderGPUResources(*slot.obj);
	}

	// Destroy the screen-space quad sampler if it was created
	if (screenQuadSampler.idx != bgfx::kInvalidHandle)
		bgfx::destroy(screenQuadSampler);

	ddShutdown();
	ImGui_ImplWin32_Shutdown();
    imguiDestroy();
    bgfx::shutdown();
    ArenaFreeAll(&rendererFrameArena);
    rendererPersistentAllocator->meClear(true);
}

void BgfxRendererBackend::BeginImguiContext()
{
	ImGui_ImplWin32_NewFrame();
	OSStateView& osData = *GetEngineCtx()->osData;
	u32 windowWidth = osData.windowWidth;
	u32 windowHeight = osData.windowHeight;
    const meMouseInput& mouseState = osData.mouseState;
    imguiBeginFrame(mouseState.mousePosScreen.x
					,  mouseState.mousePosScreen.y
					,  (mouseState.IsMouseButtonDown(meMouseButton::LBUTTON) ? IMGUI_MBUT_LEFT   : 0)
					| (mouseState.IsMouseButtonDown(meMouseButton::RBUTTON) ? IMGUI_MBUT_RIGHT  : 0)
					| (mouseState.IsMouseButtonDown(meMouseButton::MBUTTON) ? IMGUI_MBUT_MIDDLE : 0)
					, mouseState.scroll
					, u16(windowWidth)
					, u16(windowHeight)
					);
}

void BgfxRendererBackend::EndImguiContext()
{
    imguiEndFrame();
}

static bgfx::UniformType::Enum meShaderUniformTypeToBgfx(meUniformDataType type)
{
	switch (type)
	{
		case meUniformDataType::UNIFORM_FLOAT:
		case meUniformDataType::UNIFORM_VEC4:
		case meUniformDataType::UNIFORM_VEC3:
		case meUniformDataType::UNIFORM_VEC2:
			return bgfx::UniformType::Enum::Vec4;
		case meUniformDataType::UNIFORM_SAMPLER:
			return bgfx::UniformType::Enum::Sampler;
		case meUniformDataType::UNIFORM_MAT3:
			return bgfx::UniformType::Enum::Mat3;
		case meUniformDataType::UNIFORM_MAT4:
			return bgfx::UniformType::Enum::Mat4;
		default: ME_ASSERT(false);
	}
	ME_ASSERT(false);
	return bgfx::UniformType::Enum::Sampler;
}

// refcounted memory that bgfx can use and keep alive
// so if we remove all refs to it, and bgfx still needs it it'll stay around until bgfx is done
const bgfx::Memory* MakeUploadRef(const meSpanShared& shrSpan)
{
    bgfx::ReleaseFn releaseFn = nullptr;
    void* userData = nullptr;
    if (shrSpan.owner)
	{
	    // owning span means we provide our own release function, and make sure a ref is kept that is owned by bgfx
		releaseFn = +[](void* allocation, void* userData)
    	{
            meSharedPtr<void>* ptr = (meSharedPtr<void>*)userData;
            // runs dtor on the shared ptr. This way, bgfx's release fn releases "their" side of the refcount
            MEDELETE(GetDefaultAllocator(), meSharedPtr<void>, ptr);
    	};
		userData = MENEW(GetDefaultAllocator(), meSharedPtr<void>, shrSpan.owner);
	}
	// else... non-owning span means we give bgfx a non-owning ref
	return bgfx::makeRef(shrSpan.data, shrSpan.size, releaseFn, userData);
}

u64 BgfxRendererBackend::CreateVertexBuffer(
	const meSpanShared& bufferMem,
	meMeshVertexLayoutType layout)
{
    ME_PROFILE_FUNCTION();
	if (TEST_BIT(layout, meMeshVertexLayoutType_Index16) || TEST_BIT(layout, meMeshVertexLayoutType_Index32))
	{
		// if Index bit is specified, no other bits may be specified
		// (Cannot interleave index buffers with other data)
		ME_ASSERT((layout & (~(NTH_BIT(meMeshVertexLayoutType_Index16) | NTH_BIT(meMeshVertexLayoutType_Index32)))) == 0);
		u32 result = bgfx::createIndexBuffer(MakeUploadRef(bufferMem), TEST_BIT(layout, meMeshVertexLayoutType_Index32) ? BGFX_BUFFER_INDEX32 : BGFX_BUFFER_NONE).idx;
		return result;
	}
	bgfx::VertexLayout v_layout;
	v_layout.begin();
	if (TEST_BIT(layout, meMeshVertexLayoutType_Position)) v_layout.add(bgfx::Attrib::Position,  3, bgfx::AttribType::Float);
	if (TEST_BIT(layout, meMeshVertexLayoutType_Normal)) v_layout.add(bgfx::Attrib::Normal,  3, bgfx::AttribType::Float);
	if (TEST_BIT(layout, meMeshVertexLayoutType_Tangent)) v_layout.add(bgfx::Attrib::Tangent,  3, bgfx::AttribType::Float);
	if (TEST_BIT(layout, meMeshVertexLayoutType_TexCoord0)) v_layout.add(bgfx::Attrib::TexCoord0,  2, bgfx::AttribType::Float);
	if (TEST_BIT(layout, meMeshVertexLayoutType_Color)) v_layout.add(bgfx::Attrib::Color0,  4, bgfx::AttribType::Float);
	if (TEST_BIT(layout, meMeshVertexLayoutType_Weights)) v_layout.add(bgfx::Attrib::Weight,  1, bgfx::AttribType::Float);
	v_layout.end();
	u32 result = bgfx::createVertexBuffer(MakeUploadRef(bufferMem), v_layout).idx;
	return result;
}

u64 BgfxRendererBackend::CreateShaderUniform(
	StringView name,
	meUniformDataType type)
{
	u64 result = bgfx::createUniform(name.cstr(), meShaderUniformTypeToBgfx(type)).idx;
	return result;
}

u64 BgfxRendererBackend::CreateShaderProgram(meSpan fsMem, meSpan vsMem)
{
    ME_PROFILE_FUNCTION();
	const bgfx::Memory* fsmem = bgfx::alloc(fsMem.size+1);
	ME_MEMCPY(fsmem->data, fsMem.data, fsMem.size);
	fsmem->data[fsmem->size-1] = '\0';

	const bgfx::Memory* vsmem = bgfx::alloc(vsMem.size+1);
	ME_MEMCPY(vsmem->data, vsMem.data, vsMem.size);
	vsmem->data[vsmem->size-1] = '\0';

	bgfx::ShaderHandle fsHandle = bgfx::createShader(fsmem);
	bgfx::ShaderHandle vsHandle = bgfx::createShader(vsmem);
	bgfx::ProgramHandle program = bgfx::createProgram(vsHandle, fsHandle, true);
	if (!bgfx::isValid(program))
	{
		LOG_ERROR(Bgfx, "Shader program was ill-formed somehow...");
	}
	return program.idx;
}

void BgfxRendererBackend::DestroyShaderProgram(u64 programHandle)
{
    ME_PROFILE_FUNCTION();
	bgfx::destroy(bgfx::ProgramHandle{ static_cast<u16>(programHandle) });
}

u64 BgfxRendererBackend::UploadTextureToGPU(const meSpanShared& textureMem, u32 channels, u32 width, u32 height)
{
    ME_PROFILE_FUNCTION();
	const bgfx::Memory* imgMem = MakeUploadRef(textureMem);
	bgfx::TextureFormat::Enum format = bgfx::TextureFormat::Enum::RGBA8;
	if (channels == 3)
	{
		format = bgfx::TextureFormat::Enum::RGB8;
	}
	bgfx::TextureHandle tex = bgfx::createTexture2D(
		width, height, false, 1, format, BGFX_TEXTURE_NONE | BGFX_SAMPLER_NONE, imgMem);
	return tex.idx;
}

void BgfxRendererBackend::DestroyGPUTexture(u64 textureHandle)
{
    ME_PROFILE_FUNCTION();
	bgfx::destroy(static_cast<bgfx::TextureHandle>(textureHandle));
}

void* BgfxRendererBackend::RenderScene(RenderInput* input)
{
    ME_PROFILE_FUNCTION();
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x443355FF, 1.0f, 0);
	bgfx::touch(0);

	DebugDrawEncoder dde;
	dde.begin(0);
	dde.drawAxis(0.0f, 0.0f, 0.0f);
	dde.drawGrid(Axis::Y, { 0.0f, 0.0f, 0.0f }, 50);
	ME_ON_SCOPE_EXIT([&dde](){ dde.end(); });


	// TODO: editor toggle?
	const meCamera& cam = input->editorCtx.editorCamera;

    glm::mat4 projectionFromView = cam.GetProjectionFromViewMatrix();
    glm::mat4 viewFromWorld = cam.GetViewFromWorldMatrix();
	bgfx::setViewTransform(0, glm::value_ptr(viewFromWorld), glm::value_ptr(projectionFromView));

    auto renderRegistry = meGetCurrentRegistry().access();
    meRegistrySnapshotRestore(*renderRegistry, input->snapshot);
    entt::view<RenderRequired> renderables = entt::as_view{*renderRegistry};
    for (auto [entity, transform, meshRef] : renderables.each())
    {
        glm::mat4 worldFromModel = transform.ToWorldFromModelMatrix();
        bool selected = renderRegistry->all_of<EntityFlag_Selected>(entity);
        ScopedAssetLockR<meMesh> mesh(meshRef);
		if (mesh && mesh->IsLoaded())
		{
			ScopedAssetLockW<meMaterial> material(mesh->material);
			if (!material)
			{
				continue;
			}
			const meTypedAsset<MATexture>& diffuseTexture = material->textureHandles[meMaterialTextureType::Diffuse];
			ScopedAssetLockR<meTexture> diffuseTex(diffuseTexture);

			ScopedAssetLockW<meShader> shader(material->shaderHandle);
			if (!shader)
			{
				continue;
			}
            float previousSelection = material->editorData.x;
            material->editorData.x = selected ? 1.0f : 0.0f;
            for (DynArray_Foreach(shader->uniformHandles, uniformIdx))
            {
                meShaderUniform& uniform = shader->uniformHandles[uniformIdx];
                if (!uniform.RefreshInternalUniformData(*material))
                {
                    continue;
                }
                bgfx::setUniform(bgfx::UniformHandle(uniform.handle), uniform.uniformData);
            }
            material->editorData.x = previousSelection;

			bgfx::ProgramHandle program = bgfx::ProgramHandle(shader->program);
			//renderScreenSpaceQuad(proj, 0, program, 0, 0, 256, 256, bgfxDiffuseTex);

			bgfx::setTransform(&worldFromModel[0]);

			bgfx::setVertexBuffer(0, bgfx::VertexBufferHandle { static_cast<u16>(mesh->vertBuffer.bufferHandle) });
			if (mesh->idxBuffer.IsValid())
			{ // meshes without index buffers are valid, and used for generated shapes meshes
				bgfx::setIndexBuffer(bgfx::IndexBufferHandle { static_cast<u16>(mesh->idxBuffer.bufferHandle) });
			}
			if (mesh->normBuffer.IsValid())
			{
				bgfx::setVertexBuffer(1, bgfx::VertexBufferHandle { static_cast<u16>(mesh->normBuffer.bufferHandle) });
			}
			if (mesh->texcoordBuffer.IsValid())
			{
				bgfx::setVertexBuffer(2, bgfx::VertexBufferHandle { static_cast<u16>(mesh->texcoordBuffer.bufferHandle) });
			}
			if (diffuseTex && diffuseTex->IsValid())
			{
				bgfx::setTexture(0, bgfx::UniformHandle { static_cast<u16>(diffuseTex->sampler) }, bgfx::TextureHandle{static_cast<u16>(diffuseTex->buffer.bufferHandle)}, diffuseTex->samplingFlags);
			}
			bgfx::setState(BGFX_STATE_WRITE_RGB
						   | BGFX_STATE_WRITE_A
						   | BGFX_STATE_WRITE_Z
						   | BGFX_STATE_DEPTH_TEST_LESS
						   | BGFX_STATE_CULL_CW
						   | BGFX_STATE_MSAA);
			bgfx::submit(0, program);
		}
	}

    ArenaClear(&rendererFrameArena);
    bgfx::frame();

    return nullptr;
}

struct PosTexCoord0Vertex
{
	float m_x;
	float m_y;
	float m_z;
	float m_u;
	float m_v;

	static void init()
	{
		ms_layout
		.begin()
		.add(bgfx::Attrib::Position,  3, bgfx::AttribType::Float)
		.add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
		.end();
	}

	static bgfx::VertexLayout ms_layout;
};

void BgfxRendererBackend::PushLine(
	const glm::vec3& start,
	const glm::vec3& end,
	const glm::vec4& color)
{
	UNIMPLEMENTED();
}

void BgfxRendererBackend::Push2DBox(
		const glm::vec2& start,
		const glm::vec2& end,
		const glm::vec4& color)
{
	bgfx::TextureHandle tex = bgfx::TextureHandle { static_cast<u16>(meTextureGetPool().GetBadData().buffer.bufferHandle) };
	renderScreenSpaceQuad(
		glm::mat4(), 0,
		bgfx::ProgramHandle(), start.x, start.y, end.x - start.x, end.y - start.y, tex);
}

bgfx::VertexLayout PosTexCoord0Vertex::ms_layout;

void BgfxRendererBackend::renderScreenSpaceQuad(const glm::mat4& proj,
						   uint8_t _view,
						   bgfx::ProgramHandle _program,
						   float _x, float _y, float _width, float _height,
						   bgfx::TextureHandle tex)
{
	bgfx::TransientVertexBuffer tvb;
	bgfx::TransientIndexBuffer tib;
	if (screenQuadSampler.idx == bgfx::kInvalidHandle)
	{
		PosTexCoord0Vertex::init();
		StringView uniformName = meMaterialGetTextureTypeName(Diffuse);
		screenQuadSampler = bgfx::createUniform(uniformName.cstr(), bgfx::UniformType::Sampler);
	}
	if (bgfx::allocTransientBuffers(&tvb, PosTexCoord0Vertex::ms_layout, 4, &tib, 6) )
	{

		PosTexCoord0Vertex* vertex = (PosTexCoord0Vertex*)tvb.data;

		float zz = 0.0f;

		const float minx = _x;
		const float maxx = _x + _width;
		const float miny = _y;
		const float maxy = _y + _height;

		float minu = -1.0f;
		float minv = -1.0f;
		float maxu =  1.0f;
		float maxv =  1.0f;

		vertex[0].m_x = minx;
		vertex[0].m_y = miny;
		vertex[0].m_z = zz;
		vertex[0].m_u = minu;
		vertex[0].m_v = minv;

		vertex[1].m_x = maxx;
		vertex[1].m_y = miny;
		vertex[1].m_z = zz;
		vertex[1].m_u = maxu;
		vertex[1].m_v = minv;

		vertex[2].m_x = maxx;
		vertex[2].m_y = maxy;
		vertex[2].m_z = zz;
		vertex[2].m_u = maxu;
		vertex[2].m_v = maxv;

		vertex[3].m_x = minx;
		vertex[3].m_y = maxy;
		vertex[3].m_z = zz;
		vertex[3].m_u = minu;
		vertex[3].m_v = maxv;

		uint16_t* indices = (uint16_t*)tib.data;

		indices[0] = 0;
		indices[1] = 2;
		indices[2] = 1;
		indices[3] = 0;
		indices[4] = 3;
		indices[5] = 2;

		glm::mat4 modelMat = glm::mat4();
		bgfx::setTransform(&modelMat[0]);

		glm::mat4 view = glm::mat4();
		bgfx::setViewTransform(0, glm::value_ptr(view), glm::value_ptr(proj));


		bgfx::setState(BGFX_STATE_WRITE_RGB
					   | BGFX_STATE_WRITE_A
					   | BGFX_STATE_WRITE_Z
					   | BGFX_STATE_DEPTH_TEST_LESS
					   //| BGFX_STATE_CULL_CCW
					   | BGFX_STATE_MSAA);
		bgfx::setTexture(0, screenQuadSampler, tex);
		bgfx::setIndexBuffer(&tib);
		bgfx::setVertexBuffer(0, &tvb);
		bgfx::submit(_view, _program);
	}
}
