#ifndef SHADER_LOADER_HPP
#define SHADER_LOADER_HPP

#include <memory>
#include <string>

#include "Resource.hpp"
#include "ShaderProgram.hpp"

class IRenderAdapter;

namespace ShaderLoader {
    struct ReadResult { ShaderSources sources; ShaderVersion version; std::string error; bool changed = false; };
    ShaderVersion GetVersion(const std::string& basePath);
    ReadResult ReadSources(const std::string& basePath);
    // Call and release the returned handle on the render thread.
	std::shared_ptr<Resource<ShaderProgram>> Load(const std::string& basePath, IRenderAdapter& renderer);
}

#endif