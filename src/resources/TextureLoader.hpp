#ifndef TEXTURE_LOADER_HPP
#define TEXTURE_LOADER_HPP

#include <string>

#include "Texture.hpp"

namespace TextureLoader {

	bool ParseToData(const std::string& path, TextureData& out);
}

#endif