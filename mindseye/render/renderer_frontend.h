#pragma once

#include "core/me_system.h"
#include "scene/me_scene.h"
#include "scene/me_registry_snapshot.h"
#include "render/me_shader.h"
#include "render/me_mesh.h"
#include "editor/me_editor.h"
#include "core/me_arena.h"
#include "entt/entity/helper.hpp"
struct EngineContext;

enum RendererBackendType
{
    NONE,
    VULKAN,
    BGFX,
};
#define RENDERER_BACKEND (RendererBackendType::BGFX)

using RenderRequired = entt::get_t<meTransform, meTypedAsset<MAMesh>>;
using RenderOptional = entt::type_list<EntityFlag_Selected>;
using RenderExcluded = entt::exclude_t<EntityFlag_Hidden>;
using RenderComponents = entt::type_list_cat_t<RenderRequired::type, RenderOptional>;

// after creation, intended as a readonly container
// of *everything* the renderer needs to render *any* frame.
struct RenderInput
{
    meRegistrySnapshot<RenderComponents> snapshot;
	EditorContext editorCtx;
	OSStateView osData = {}; // window width/height, mouse state, etc
};

struct RendererFrontend
{
    meProtectedEntityRegistry registry;
    RendererBackendType backendType = NONE;
    meAllocator* rendererPersistentAllocator = nullptr;
    Arena rendererFrameArena = {};
    bool rendererLoggingEnabled = false;

	virtual void PushLine(
		const glm::vec3& start,
		const glm::vec3& end,
		const glm::vec4& color) {}

	virtual void Push2DBox(
		const glm::vec2& start,
		const glm::vec2& end,
		const glm::vec4& color) {}


    virtual bool Initialize(EngineContext* engine) = 0;
    virtual void Teardown(EngineContext* engine) {}

    // takes in all the input the renderer needs to render a frame. Outputs a framebuffer (handle)
    virtual void* RenderScene(RenderInput* input) { return nullptr; }

	// each renderer backend is responsible for drawing the ImDrawData imgui produces
	virtual void BeginImguiContext() {}
	virtual void EndImguiContext() {}

	// the vertex layout is a bitfield of all interleaved types. Use NTH_BIT to bitwise-or together the desired buffer types
	virtual u64 CreateVertexBuffer(const meSpanShared& bufferMem, meMeshVertexLayoutType layout) { return U32_INVALID_ID; }
	virtual u64 CreateShaderUniform(StringView name, meUniformDataType type) { return U32_INVALID_ID; }
	virtual u64 CreateShaderProgram(meSpan fsMem, meSpan vsMem) { return U32_INVALID_ID; }
	virtual void DestroyShaderProgram(u64 programHandle) {}
	virtual u64 UploadTextureToGPU(const meSpanShared& textureMem, u32 channels, u32 width, u32 height) { return U32_INVALID_ID; }
	virtual void DestroyGPUTexture(u64 textureHandle) {}
    virtual bool SupportsRayTracing() const { return false; }
};

struct meRenderSystem : public meSystem
{
    bool Init(EngineContext* engine);
};

void RendererTeardown();
RendererFrontend& RendererGetMain();
