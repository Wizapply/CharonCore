// flexbody の glTF を読む（loadFlexMesh）。cgltf の実装は physics/MeshCollision.cpp の
// 1 か所にあり、ここは同じ wiz_ 付きの名前（core/CgltfPrefix.h）で呼ぶだけ。
#include "nodebeam/FlexBody.h"

#include <algorithm>

#include "core/AssetError.h"
#include "core/AssetFileRule.h"
#include "core/CgltfPrefix.h"
#include <cgltf.h>

namespace wizengine {
namespace nodebeam {

namespace {
Vec3 transformPoint(const float* m, float x, float y, float z) {
    return Vec3{double(m[0] * x + m[4] * y + m[8] * z + m[12]),
                double(m[1] * x + m[5] * y + m[9] * z + m[13]),
                double(m[2] * x + m[6] * y + m[10] * z + m[14])};
}
}  // namespace

bool loadFlexMesh(const std::string& file, FlexMeshData& out, std::string& reason) {
    out.primitives.clear();
    if (!wizengine::assetFileAllowed(file)) {
        reason = "'" + file + "' is not a file name relative to assets/";
        return false;
    }
    const std::string path = assetPath(file);
    cgltf_options options = {};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&options, path.c_str(), &data) != cgltf_result_success) {
        reason = "'" + file + "' could not be read as glTF / GLB";
        return false;
    }
    if (cgltf_load_buffers(&options, data, path.c_str()) != cgltf_result_success) {
        reason = "'" + file + "': mesh buffers could not be loaded";
        cgltf_free(data);
        return false;
    }
    std::size_t vertexTotal = 0;
    for (cgltf_size n = 0; n < data->nodes_count; ++n) {
        const cgltf_node* node = &data->nodes[n];
        if (!node->mesh) continue;
        float world[16];
        cgltf_node_transform_world(node, world);
        for (cgltf_size p = 0; p < node->mesh->primitives_count; ++p) {
            const cgltf_primitive* prim = &node->mesh->primitives[p];
            if (prim->type != cgltf_primitive_type_triangles) continue;
            const cgltf_accessor* pos = nullptr;
            for (cgltf_size a = 0; a < prim->attributes_count; ++a) {
                if (prim->attributes[a].type == cgltf_attribute_type_position) {
                    pos = prim->attributes[a].data;
                    break;
                }
            }
            if (!pos || pos->count == 0) continue;
            vertexTotal += pos->count;
            if (vertexTotal > 2000000) {
                reason = "'" + file + "' has more than 2,000,000 vertices";
                cgltf_free(data);
                out.primitives.clear();
                return false;
            }
            FlexPrimitive fp;
            fp.positions.reserve(pos->count);
            for (cgltf_size v = 0; v < pos->count; ++v) {
                float xyz[3] = {0, 0, 0};
                cgltf_accessor_read_float(pos, v, xyz, 3);
                fp.positions.push_back(transformPoint(world, xyz[0], xyz[1], xyz[2]));
            }
            if (prim->indices) {
                fp.indices.reserve(prim->indices->count);
                for (cgltf_size i = 0; i + 2 < prim->indices->count; i += 3) {
                    for (int k = 0; k < 3; ++k) {
                        const cgltf_size id = cgltf_accessor_read_index(prim->indices, i + k);
                        fp.indices.push_back(std::uint32_t(std::min<cgltf_size>(id, pos->count - 1)));
                    }
                }
            } else {
                for (cgltf_size i = 0; i + 2 < pos->count; i += 3) {
                    fp.indices.insert(fp.indices.end(), {std::uint32_t(i), std::uint32_t(i + 1),
                                                         std::uint32_t(i + 2)});
                }
            }
            // 鏡像の変換（行列式が負）は巻きが反転するので戻す。
            const double det =
                double(world[0]) * (double(world[5]) * world[10] - double(world[6]) * world[9]) -
                double(world[4]) * (double(world[1]) * world[10] - double(world[2]) * world[9]) +
                double(world[8]) * (double(world[1]) * world[6] - double(world[2]) * world[5]);
            if (det < 0.0) {
                for (std::size_t t = 0; t + 2 < fp.indices.size(); t += 3) {
                    std::swap(fp.indices[t + 1], fp.indices[t + 2]);
                }
            }
            if (const cgltf_material* m = prim->material) {
                if (m->name) fp.material.name = m->name;
                if (m->has_pbr_metallic_roughness) {
                    const auto& pbr = m->pbr_metallic_roughness;
                    for (int i = 0; i < 3; ++i) fp.material.color[i] = pbr.base_color_factor[i];
                    fp.material.metallic = pbr.metallic_factor;
                    fp.material.roughness = pbr.roughness_factor;
                }
                const float e = std::max(m->emissive_factor[0],
                                         std::max(m->emissive_factor[1], m->emissive_factor[2]));
                if (e > 0.0f) {
                    const float strength =
                        m->has_emissive_strength ? m->emissive_strength.emissive_strength : 1.0f;
                    fp.material.emissive = e * strength;
                }
            }
            out.primitives.push_back(std::move(fp));
        }
    }
    cgltf_free(data);
    if (out.primitives.empty()) {
        reason = "'" + file + "' has no triangles";
        return false;
    }
    return true;
}

}  // namespace nodebeam
}  // namespace wizengine
