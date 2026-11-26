#ifndef SHADER_PROGRAM_HPP
#define SHADER_PROGRAM_HPP

#include <string>
#include <filesystem>
#include <cstdint>

struct GPUShader {
	unsigned int programId = 0;
    std::string error;
};

struct ShaderSources {
	std::string vertex;
	std::string fragment;
};

struct ShaderFileVersion {
    bool exists = false;
    std::filesystem::file_time_type modified{};
    std::uintmax_t size = 0;
    bool operator==(const ShaderFileVersion& b) const { return exists == b.exists && modified == b.modified && size == b.size; }
};
struct ShaderVersion {
    ShaderFileVersion vertex, fragment;
    bool operator==(const ShaderVersion& b) const { return vertex == b.vertex && fragment == b.fragment; }
    bool operator!=(const ShaderVersion& b) const { return !(*this == b); }
};
struct ShaderProgram {
	ShaderSources sources;
	GPUShader gpu;
    ShaderVersion loadedVersion, checkedVersion;
    bool ownsGpu = false;
    bool pending = false;
    std::uint64_t request = 0;
    std::string error, reloadError;
};

#endif