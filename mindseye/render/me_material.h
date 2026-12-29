#pragma once

struct RendererFrontend;

#include "core/me_resourcepool.h"
#include "asset/me_asset.h"

typedef meResource meMaterialID;

#define ME_MATERIAL_TEXTURE_TYPE_NAMES \
X(Diffuse) \
X(Normals) \
X(Roughness) \
X(Metallic) \
X(AO) \
X(Emissive) \
X(Displacement) \
X(Opacity) \
X(NUM_MATERIAL_TEXTURE_TYPES)

enum meMaterialTextureType : u32 
{
    #define X(matname) matname,
	ME_MATERIAL_TEXTURE_TYPE_NAMES
	#undef X
};

struct MEREFLECT(type) meMaterial : public meBaseAsset
{
    using meBaseAsset::meBaseAsset;
    
	static constexpr u32 MEMATERIAL_MAX_NAME_LEN = 50;
	char name[MEMATERIAL_MAX_NAME_LEN];
	meTypedAsset<MAShader> shaderHandle = {};
	meTypedAsset<MATexture> textureHandles[NUM_MATERIAL_TEXTURE_TYPES];
    glm::vec3 albedoTint = glm::vec3(1);
    glm::vec4 editorData = glm::vec4(0);

	meMaterial()
	{
		ME_MEMCLEAR(name, MEMATERIAL_MAX_NAME_LEN);
		for (u32 i = 0; i < NUM_MATERIAL_TEXTURE_TYPES; i++)
		{
			textureHandles[i] = {};
		}
		shaderHandle = {};
	}
};

struct meMaterialPool : public meResourcePool<meMaterial>
{
	using meResourcePool<meMaterial>::Load;
	meMaterialPool(
		meAllocator* resourceAllocator,
		meAllocator* payloadAllocator) :
	meResourcePool<meMaterial>(resourceAllocator, payloadAllocator) {}

	meAssetType GetAssetType() const
	{
		return MAMaterial;
	}


};


MEAPI meMaterialID meMaterialCreateDefault(StringView name, glm::vec3 color = glm::vec3(1));

struct meMaterialPoolSystem
{
    bool Init(EngineContext* engine);
};

meMaterialPool& meMaterialGetPool();

StringView meMaterialGetTextureTypeName(meMaterialTextureType texType);

#ifndef ME_REFLECTING
#include "generatedtypes/me_material.generated.h"
#endif
