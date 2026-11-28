#ifndef RESOURCE_HPP
#define RESOURCE_HPP

#include <string>
#include <filesystem>
#include <atomic>
#include <chrono>
#include <cstdint>

enum class ResourceState { Loading, Ready, Failed };

struct AssetFileVersion {
	bool exists = false;
	std::filesystem::file_time_type modified{};
	std::uintmax_t size = 0;
	std::error_code error;

	bool operator==(const AssetFileVersion& other) const {
		return exists == other.exists && modified == other.modified && size == other.size && error == other.error;
	}
	bool operator!=(const AssetFileVersion& other) const { return !(*this == other); }
};

struct AssetReloadState {
	AssetFileVersion loadedVersion, checkedVersion;
	std::chrono::steady_clock::time_point retryAt{};
	std::uint64_t generation = 0;
	unsigned retries = 0;
	bool pending = false;
	bool forcePending = false;
	std::string error;
};

template<typename T>
struct Resource {
	std::string path;
	T data;
	std::atomic<ResourceState> state{ ResourceState::Ready };
	AssetReloadState reload;
};


#endif
