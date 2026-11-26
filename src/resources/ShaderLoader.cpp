#include "ShaderLoader.hpp"
#include "render/IRenderAdapter.hpp"
#include "core/profiler.hpp"
#include <fstream>
#include <sstream>
namespace ShaderLoader {
ShaderVersion GetVersion(const std::string& path) {
    auto stamp = [](const std::string& name) {
        ShaderFileVersion v; std::error_code ec;
        v.exists = std::filesystem::is_regular_file(name, ec);
        if (v.exists) {
            v.modified = std::filesystem::last_write_time(name, ec);
            v.size = std::filesystem::file_size(name, ec);
        }
        return v;
    };
    return {stamp(path + ".vert"), stamp(path + ".frag")};
}
ReadResult ReadSources(const std::string& path) {
    MGE_PROFILE_SCOPE_N("ShaderRead");
    MGE_PROFILE_TEXT(path.c_str(), path.size());
    ReadResult result;
    result.version = GetVersion(path);
    try {
        auto read = [](const std::string& name) {
            std::ifstream file(name, std::ios::binary);
            if (!file) throw std::runtime_error("Cannot open " + name);
            std::ostringstream stream; stream << file.rdbuf();
            if (file.bad()) throw std::runtime_error("Cannot read " + name);
            auto source = stream.str();
            if (source.empty()) throw std::runtime_error("Empty shader: " + name);
            return source;
        };
        result.sources.vertex = read(path + ".vert");
        result.sources.fragment = read(path + ".frag");
    } catch (const std::exception& e) { result.error = e.what(); }
    result.changed = result.version != GetVersion(path);
    return result;
}
std::shared_ptr<Resource<ShaderProgram>> Load(const std::string& path, IRenderAdapter& renderer) {
    auto read = ReadSources(path);
    if (read.changed || !read.error.empty()) return nullptr;
    MGE_PROFILE_SCOPE_N("ShaderCompile");
    auto gpu = renderer.CompileShader(read.sources.vertex, read.sources.fragment);
    if (!gpu.programId) return nullptr;
    auto result = std::shared_ptr<Resource<ShaderProgram>>(new Resource<ShaderProgram>, [&renderer](auto* p) {
        renderer.ReleaseShader(p->data.gpu); delete p;
    });
    result->path = path; result->data.gpu = gpu; result->data.ownsGpu = true;
    result->data.sources = std::move(read.sources);
    result->data.loadedVersion = result->data.checkedVersion = read.version;
    return result;
}
}
