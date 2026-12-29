#include "core/me_app.h"
#include "renderer_frontend.h"

#include "core/me_core.h"
#include "render/me_texture.h"
#include "render/me_mesh.h"
#include "render/me_shader.h"

#include "bgfx_backend/bgfx_backend.h"

bool meRenderSystem::Init(EngineContext* engine)
{
    if constexpr (RENDERER_BACKEND == BGFX)
    {
        engine->renderer = MENEW(&engine->engineArena, BgfxRendererBackend);
    }
    if (!engine->renderer->Initialize(engine))
    {
        return false;
    }
    meTextureInitializeDefaults(engine);
    meMeshInitializeDefaults();
    meShaderInitializeDefaults(engine);
    return true;
}

void RendererTeardown()
{

}

RendererFrontend& RendererGetMain()
{
	return *GetEngineCtx()->renderer;
}
