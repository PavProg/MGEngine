#include "MeshLoader.hpp"

#include "tinyobj/tiny_obj_loader.h"

#include <limits>

namespace MeshLoader {
    bool ParseToData(const std::string& path, MeshData& md) {
        tinyobj::attrib_t attrib;
        std::vector<tinyobj::shape_t> shapes;
        std::vector<tinyobj::material_t> materials;
        std::string warn, err;
        bool ok = tinyobj::LoadObj(&attrib, &shapes, &materials, &warn, &err, path.c_str());
        if (!ok || warn.find("indices out of bounds") != std::string::npos) return false;
        for (const auto& shape : shapes) {
            for (const auto& idx : shape.mesh.indices) {
                if (idx.vertex_index < 0 || static_cast<std::size_t>(idx.vertex_index) >= attrib.vertices.size() / 3 ||
                    (idx.normal_index >= 0 && static_cast<std::size_t>(idx.normal_index) >= attrib.normals.size() / 3) ||
                    (idx.texcoord_index >= 0 && static_cast<std::size_t>(idx.texcoord_index) >= attrib.texcoords.size() / 2) ||
                    md.vertices.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max())) {
                    return false;
                }
                Vertex v{};
                const auto position = static_cast<std::size_t>(idx.vertex_index) * 3;
                v.position = {
                    attrib.vertices[position],
                    attrib.vertices[position + 1],
                    attrib.vertices[position + 2]
                };
                if (idx.normal_index >= 0) {
                    const auto normal = static_cast<std::size_t>(idx.normal_index) * 3;
                    v.normal = {attrib.normals[normal], attrib.normals[normal + 1], attrib.normals[normal + 2]};
                }
                if (idx.texcoord_index >= 0) {
                    const auto uv = static_cast<std::size_t>(idx.texcoord_index) * 2;
                    v.uv = {attrib.texcoords[uv], attrib.texcoords[uv + 1]};
                }
                md.indices.push_back(static_cast<std::uint32_t>(md.vertices.size()));
                md.vertices.push_back(v);
            }
        }
        return !md.indices.empty() && md.indices.size() % 3 == 0;
    }
}
