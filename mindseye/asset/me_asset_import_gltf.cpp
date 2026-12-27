#include "core/me_log.h"
#include "asset/me_asset_import_gltf.h"
#include "asset/me_asset_index.h"
#include "core/me_app.h"
#include "core/me_filesystem.h"
#include "core/containers/me_blocklist.h"
#include "core/containers/me_map.h"
#include "external/stb/stb_image.h"
#include "external/cgltf.h"
#include "render/me_material.h"
#include "render/me_mesh.h"
#include "render/me_texture.h"
#include "scene/me_scene.h"

ME_DEFINE_LOG_CATEGORY(AssetImportGltf);

static String AssetNameFromImportFilename(StringView path)
{
    StringView filename = meFsGetFileFromFullPath(path);
    String name = meFsRemoveExt(filename);
    for (u64 i = 0; i < name.len; ++i)
    {
        if (name.data[i] == '.')
        {
            name.data[i] = '_';
        }
    }
    return name;
}

static bool ImportDestinationAvailable(StringView filename)
{
    String path = meAssetGetAbsPathForResource(filename);
    OSFileReference file;
    file.InitWithoutOpening(path);
    if (meOSFileExists(file))
    {
        LOG_ERROR(AssetImportGltf, "Cannot import asset. destination already exists: {}", LogSV(path));
        return false;
    }
    return true;
}

static bool DecodeImage(meTexture& texture, meAllocator* allocator, meSpan bytes)
{
    if (!bytes || bytes.size > INT_MAX)
    {
        return false;
    }
    s32 width, height, numChannels;
    u8* pixels = stbi_load_from_memory((u8*)bytes.data, (s32)bytes.size, &width, &height, &numChannels, STBI_default);
    if (!pixels)
    {
        LOG_ERROR(AssetImportGltf, "Failed to decode image: {}", stbi_failure_reason());
        return false;
    }
    if (numChannels == 3)
    {
        texture.textureFormat = meTextureFormat_RGB8;
    }
    else if (numChannels == 4)
    {
        texture.textureFormat = meTextureFormat_RGBA8;
    }

    texture.width = width;
    texture.height = height;
    texture.buffer.cpuData = MEALLOC(allocator, (u64)width * height * numChannels);
    ME_MEMCPY(texture.buffer.cpuData.data, pixels, texture.buffer.cpuData.size);
    stbi_image_free(pixels);
    return true;
}

static bool ImportImage(meTexture& texture, meAllocator* allocator, StringView directory, const cgltf_image& image)
{
    if (image.buffer_view)
    {
        meSpan bytes(cgltf_buffer_view_data(image.buffer_view), image.buffer_view->size);
        return DecodeImage(texture, allocator, bytes);
    }
    if (!image.uri)
    {
        return false;
    }

    StringView uri = StringFromCString(image.uri);
    if (FindInString(uri, STRING_LIT("data:")) == 0)
    {
        StringView marker = STRING_LIT(";base64,");
        s32 offset = FindInString(uri, marker);
        if (offset < 0)
        {
            return false;
        }
        char* data = image.uri + offset + marker.len;
        u64 length = CStringLength(data);
        if (!length || length % 4)
        {
            return false;
        }
        u64 size = length / 4 * 3 - (data[length - 1] == '=') - (data[length - 2] == '=');
        cgltf_options options = {};
        void* bytes = nullptr;
        if (cgltf_load_buffer_base64(&options, size, data, &bytes) != cgltf_result_success)
        {
            return false;
        }
        bool ok = DecodeImage(texture, allocator, meSpan(bytes, size));
        MEFREE(GetDefaultAllocator(), bytes);
        return ok;
    }

    String filename = uri;
    cgltf_decode_uri(filename.data);
    StringView path = StringFormatTmp("%.*s/%s", STRING_VAARGS(directory), filename.cstr());
    meMemoryMappedFile mapping;
    if (!meOSMapFile(mapping, path, OSFileFlags_OnlyIfExists | OSFileFlags_ScopedFile | OSFileFlags_ReadOnly))
    {
        return false;
    }
    return DecodeImage(texture, allocator, mapping.shrSpan);
}

static bool ImportGeometry(meMesh& out, meAllocator* allocator, const cgltf_primitive& prim)
{
    u64 vertices = 0;
    for (u64 i = 0; i < prim.attributes_count; ++i)
    {
        cgltf_attribute& attr = prim.attributes[i];
        if (attr.index != 0)
        {
            continue;
        }
        meGPUBuffer* buffer = nullptr;
        u32 components = 3;
        switch (attr.type)
        {
        case cgltf_attribute_type_position:
            buffer = &out.vertBuffer;
            break;
        case cgltf_attribute_type_normal:
            buffer = &out.normBuffer;
            break;
        case cgltf_attribute_type_texcoord:
            buffer = &out.texcoordBuffer;
            components = 2;
            break;
        default:
            continue;
        }
        if (cgltf_num_components(attr.data->type) != components)
        {
            return false;
        }
        u64 count = attr.data->count * components;
        float* values = MEALLOC(allocator, count * sizeof(float));
        if (cgltf_accessor_unpack_floats(attr.data, values, count) != count)
        {
            return false;
        }
        buffer->cpuData = meSpan(values, count * sizeof(float));
        if (buffer == &out.vertBuffer)
        {
            vertices = attr.data->count;
            if (!vertices)
            {
                return false;
            }
            glm::vec3 first = glm::make_vec3(values);
            out.meshBounds = BoundingBox(first, first);
            for (u64 j = 3; j < count; j += 3)
            {
                glm::vec3 pos = glm::make_vec3(values + j);
                out.meshBounds.min = glm::min(out.meshBounds.min, pos);
                out.meshBounds.max = glm::max(out.meshBounds.max, pos);
            }
        }
    }
    bool sparseIndices = prim.indices && prim.indices->is_sparse;
    if (!vertices || sparseIndices)
    {
        return false;
    }
    u64 count = prim.indices ? prim.indices->count : vertices;
    bool wide = vertices > 65535;
    out.indexLayout = wide ? meMeshVertexLayoutType_Index32 : meMeshVertexLayoutType_Index16;
    out.idxBuffer.cpuData = MEALLOC(allocator, count * (wide ? sizeof(u32) : sizeof(u16)));
    for (u64 i = 0; i < count; ++i)
    {
        u64 index = prim.indices ? cgltf_accessor_read_index(prim.indices, i) : i;
        if (wide)
        {
            ((u32*)out.idxBuffer.cpuData.data)[i] = (u32)index;
        }
        else
        {
            ((u16*)out.idxBuffer.cpuData.data)[i] = (u16)index;
        }
    }
    return true;
}

struct GltfImport
{
    EngineContext& engine;
    String name;
    StringView directory;
    meMap<const cgltf_image*, meAsset> textures = {};
    meMap<const cgltf_material*, meAsset> materials = {};
    meMap<const cgltf_primitive*, meAsset> meshes = {};
    struct Pending
    {
        meAsset asset;
        String path;
    };
    meBlockList<Pending> pending{GetDefaultAllocator()};

    ~GltfImport()
    {
        // Force the next request through normal deserialization and GPU initialization.
        for (Pending& item : pending)
        {
            meAssetUnloadBlocking(SPAN_FROM_TYPED_SINGLE(item.asset));
        }
    }

    bool Write()
    {
        // Publish the root last, after all referenced files have been written.
        for (u32 i = pending.size; i > 0; --i)
        {
            Pending& item = pending.get(i - 1);
            meAsset& asset = item.asset;
            meAssetLoader* loader = engine.assetSystem->assetLoaders[asset.id.GetType()];
            meAssetIndexRegisterRelation(item.path, asset.id);
            if (!loader->meAssetWrite(asset))
            {
                return false;
            }
        }
        return true;
    }

    bool Create(meAsset& asset, meAssetType type)
    {
        StringView path = name;
        if (!pending.empty())
        {
            path = StringFormatTmp("%s_%u", name.cstr(), pending.size);
        }
        path = meAssetEnsurePathHasGoodExtension(path, type);
        if (!ImportDestinationAvailable(path))
        {
            return false;
        }
        asset = meAssetCreateNewAsset(type, meResourceType_TemplateAsset);
        pending.push({asset, path});
        return true;
    }

    bool Texture(meTypedAsset<MATexture>& slot, const cgltf_texture_view& view)
    {
        if (!view.texture)
        {
            return true;
        }
        cgltf_image* image = view.texture->image;
        if (!image)
        {
            return false;
        }
        meAsset& asset = textures[image];
        if (!asset.isValid())
        {
            if (!Create(asset, MATexture))
            {
                return false;
            }
            meTexture& texture = engine.textureSystem->Get(asset);
            char* imageName = image->name ? image->name : view.texture->name;
            StringFormatIntoBuf(texture.name, "%s", imageName ? imageName : "Texture");
            meAllocator* allocator = engine.textureSystem->GetPayloadAllocator();
            if (!ImportImage(texture, allocator, directory, *image))
            {
                return false;
            }
        }
        slot = asset;
        return true;
    }

    bool Material(meTypedAsset<MAMaterial>& slot, const cgltf_material* source)
    {
        meAsset& asset = materials[source];
        if (asset.isValid())
        {
            slot = asset;
            return true;
        }
        if (!Create(asset, MAMaterial))
        {
            return false;
        }
        slot = asset;
        meMaterial& material = engine.materialSystem->Get(asset);
        StringFormatIntoBuf(material.name, "%s", source && source->name ? source->name : "Material");
        meTypedAsset<MATexture>* slots = material.textureHandles;
        if (source)
        {
            if (!Texture(slots[Diffuse], source->pbr_metallic_roughness.base_color_texture))
            {
                return false;
            }
            if (!Texture(slots[Normals], source->normal_texture))
            {
                return false;
            }
            if (!Texture(slots[Roughness], source->pbr_metallic_roughness.metallic_roughness_texture))
            {
                return false;
            }
            slots[Metallic] = slots[Roughness];
            if (!Texture(slots[AO], source->occlusion_texture))
            {
                return false;
            }
            if (!Texture(slots[Emissive], source->emissive_texture))
            {
                return false;
            }
        }

        glm::vec4 rgba(1.0f);
        if (source && source->has_pbr_metallic_roughness)
        {
            rgba = glm::make_vec4(source->pbr_metallic_roughness.base_color_factor);
        }
        if (slots[Diffuse].isValid())
        {
            material.albedoTint = glm::vec3(rgba);
            return true;
        }

        meAsset color;
        if (!Create(color, MATexture))
        {
            return false;
        }
        meTexture& texture = engine.textureSystem->Get(color);
        StringFormatIntoBuf(texture.name, "Base Color");
        texture.width = texture.height = 1;
        texture.textureFormat = meTextureFormat_RGBA8;
        u32* pixel = MEALLOC(engine.textureSystem->GetPayloadAllocator(), sizeof(u32));
        *pixel = PackFloatsToU32(rgba.r, rgba.g, rgba.b, rgba.a);
        texture.buffer.cpuData = meSpan(pixel, sizeof(u32));
        slots[Diffuse] = color;
        return true;
    }

    bool Mesh(meAsset& asset, const cgltf_mesh& mesh, const cgltf_primitive& prim)
    {
        if (prim.type != cgltf_primitive_type_triangles || prim.has_draco_mesh_compression)
        {
            return false;
        }
        meMesh& out = engine.meshSystem->Get(asset);
        meAllocator* allocator = engine.meshSystem->GetPayloadAllocator();
        out.name = String(StringFromCString(mesh.name ? mesh.name : "Mesh"), allocator);
        if (!Material(out.material, prim.material))
        {
            return false;
        }

        return ImportGeometry(out, allocator, prim);
    }

    bool Node(meScene& scene, const cgltf_node& node)
    {
        // Scene entities are flat and each holds one mesh with one material.
        float world[16];
        cgltf_node_transform_world(&node, world);
        u64 count = node.mesh ? node.mesh->primitives_count : 1;
        for (u64 i = 0; i < count; ++i)
        {
            meAsset asset;
            if (!Create(asset, MAEntity))
            {
                return false;
            }
            meEntity& entity = *(meEntity*)asset.runtimeContent.get();
            {
                auto registry = meGetCurrentRegistry().access();
                entity.handle.emplace<meTransform>(glm::make_mat4(world));
                entity.handle.emplace<EntityName>(StringFromCString(node.name ? node.name : "Entity"));
            }
            if (node.mesh)
            {
                cgltf_primitive& prim = node.mesh->primitives[i];
                meAsset& meshAsset = meshes[&prim];
                if (!meshAsset.isValid())
                {
                    if (!Create(meshAsset, MAMesh))
                    {
                        return false;
                    }
                    if (!Mesh(meshAsset, *node.mesh, prim))
                    {
                        return false;
                    }
                }
                meMesh& mesh = engine.meshSystem->Get(meshAsset);
                auto registry = meGetCurrentRegistry().access();
                entity.handle.emplace<meTypedAsset<MAMesh>>(meshAsset.id);
                entity.handle.emplace<BoundingBox>(mesh.meshBounds);
            }
            DynArrayPush(scene.entities, meTypedAsset<MAEntity>(asset.id));
        }
        for (u64 i = 0; i < node.children_count; ++i)
        {
            if (!Node(scene, *node.children[i]))
            {
                return false;
            }
        }
        return true;
    }
};

static bool ImportGltf(EngineContext& engine, OSFileReference& file, meAssetType type)
{
    String path = file.GetPath();
    GltfImport import{engine, AssetNameFromImportFilename(path), msFsGetDirFromPath(path)};
    meAsset out;

    meMemoryMappedFile mapping;
    if (!meOSMapFile(mapping, path, OSFileFlags_OnlyIfExists | OSFileFlags_ScopedFile | OSFileFlags_ReadOnly))
    {
        return false;
    }
    cgltf_options options = {};
    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, mapping.shrSpan.data, mapping.shrSpan.size, &raw) != cgltf_result_success)
    {
        return false;
    }
    meSharedPtr<cgltf_data> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, path.cstr()) != cgltf_result_success)
    {
        return false;
    }
    if (cgltf_validate(raw) != cgltf_result_success)
    {
        return false;
    }

    if (type == MAMesh)
    {
        if (!data->meshes_count || !data->meshes[0].primitives_count)
        {
            return false;
        }
        cgltf_mesh& mesh = data->meshes[0];
        if (data->meshes_count > 1 || mesh.primitives_count > 1)
        {
            LOG_WARN(AssetImportGltf, "Mesh import uses the first primitive. Import as a scene for all meshes.");
        }
        if (!import.Create(out, type))
        {
            return false;
        }
        if (!import.Mesh(out, mesh, mesh.primitives[0]))
        {
            return false;
        }
    }
    else if (type == MAScene)
    {
        cgltf_scene* source = data->scene ? data->scene : data->scenes;
        if (!source)
        {
            return false;
        }
        if (!import.Create(out, type))
        {
            return false;
        }
        meScene& scene = *(meScene*)out.runtimeContent.get();
        for (u64 i = 0; i < source->nodes_count; ++i)
        {
            if (!import.Node(scene, *source->nodes[i]))
            {
                return false;
            }
        }
    }

    return import.Write();
}

bool meAssetImportGltfMesh(OSFileReference& file)
{
    return ImportGltf(*GetEngineCtx(), file, MAMesh);
}

bool meAssetImportGltfScene(OSFileReference& file)
{
    EngineContext& engine = *GetEngineCtx();
    meSetCurrentRegistry(&engine.entityGlobals->templateRegistry);
    bool imported = ImportGltf(engine, file, MAScene);
    meSetCurrentRegistry(nullptr);
    return imported;
}
