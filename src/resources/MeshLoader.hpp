#ifndef MESH_LOADER_HPP
#define MESH_LOADER_HPP

#include <string>

#include "Mesh.hpp"

namespace MeshLoader {

	bool ParseToData(const std::string& path, MeshData& out);
}

#endif