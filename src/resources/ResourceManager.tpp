#ifndef RESOURCE_MANAGER_TPP
#define RESOURCE_MANAGER_TPP

#include "logger/logger.hpp"
#include "render/IRenderAdapter.hpp"
#include "MeshLoader.hpp"
#include "TextureLoader.hpp"
#include "core/profiler.hpp"
#include <cassert>
#include <type_traits>
#include <utility>

template<typename T>
std::shared_ptr<Resource<T>> ResourceManager::Load(const std::string& path) {
    assert(std::this_thread::get_id() == m_mainThread);
    if (m_stopping) return nullptr;
    if constexpr (std::is_same_v<T, ShaderProgram>) {
        return LoadShader(path, JobPriority::Normal, false);
    } else {
        return LoadAsset<T>(path, JobPriority::Normal, false);
    }
}

template<typename T>
std::shared_ptr<Resource<T>> ResourceManager::LoadAsync(const std::string& path, JobPriority priority) {
    assert(std::this_thread::get_id() == m_mainThread);
    if (m_stopping) return nullptr;
    if constexpr (std::is_same_v<T, ShaderProgram>) {
        return LoadShader(path, priority, true);
    } else {
        return LoadAsset<T>(path, priority, true);
    }
}

template<typename T>
std::shared_ptr<Resource<T>> ResourceManager::LoadAsset(const std::string& path, JobPriority priority, bool async) {
    static_assert(std::is_same_v<T, Mesh> || std::is_same_v<T, Texture>, "Unsupported resource type");
    auto& cache = m_caches[std::type_index(typeid(T))];
    auto it = cache.find(path);
    if (it != cache.end()) {
        if (auto alive = it->second.lock()) return std::static_pointer_cast<Resource<T>>(alive);
        cache.erase(it);
    }

    auto resource = std::shared_ptr<Resource<T>>(new Resource<T>{}, [disposals = m_gpuDisposals](auto* asset) {
        if (asset->state == ResourceState::Ready) {
            std::lock_guard<std::mutex> lock(disposals->mutex);
            if constexpr (std::is_same_v<T, Mesh>) disposals->meshes.push_back(asset->data.gpu);
            else disposals->textures.push_back(asset->data.gpu);
        }
        delete asset;
    });
    resource->path = path;
    resource->state = ResourceState::Loading;
    if constexpr (std::is_same_v<T, Mesh>) resource->data.gpu = m_placeholderMesh;
    else resource->data.gpu = m_placeholderTex;

    const auto version = GetAssetVersion(path);
    if (async) {
        cache.emplace(path, resource);
        QueueAsset(resource, version, priority);
        return resource;
    }

    MGE_PROFILE_SCOPE_N("LoadSync");
    MGE_PROFILE_TEXT(path.c_str(), path.size());
    AssetData<T> data;
    if (version.error || !version.exists || !ReadAsset<T>(path, data)) {
        FailAsset(*resource, "could not prepare file");
        return nullptr;
    }
    if (GetAssetVersion(path) != version || ApplyAsset(*resource, data, version) != AssetApplyResult::Applied) {
        FailAsset(*resource, "file changed during load or GPU upload failed");
        return nullptr;
    }
    resource->reload.checkedVersion = version;
    cache.emplace(path, resource);
    return resource;
}

template<typename T>
bool ResourceManager::ReadAsset(const std::string& path, AssetData<T>& data) {
    if constexpr (std::is_same_v<T, Mesh>) {
        MGE_PROFILE_SCOPE_N("MeshParse");
        MGE_PROFILE_TEXT(path.c_str(), path.size());
        return MeshLoader::ParseToData(path, data);
    } else {
        MGE_PROFILE_SCOPE_N("TextureDecode");
        MGE_PROFILE_TEXT(path.c_str(), path.size());
        return TextureLoader::ParseToData(path, data);
    }
}

template<typename T>
auto ResourceManager::ApplyAsset(Resource<T>& resource, AssetData<T>& data, const AssetFileVersion& version)
    -> AssetApplyResult {
    MGE_PROFILE_SCOPE_N("AssetUpload");
    MGE_PROFILE_TEXT(resource.path.c_str(), resource.path.size());
    const bool replacing = resource.state == ResourceState::Ready;
    AssetGpu<T> gpu;
    if constexpr (std::is_same_v<T, Mesh>) {
        gpu = m_renderer.UploadMesh(data);
        if (!gpu.vao || !gpu.vbo || !gpu.ebo || gpu.indexCount <= 0) {
            ReleaseAsset<T>(gpu);
            return AssetApplyResult::Failed;
        }
    } else {
        if (replacing) {
            data.filter = resource.data.cpuData.filter;
            data.wrap = resource.data.cpuData.wrap;
        }
        gpu = m_renderer.UploadTexture(data);
        if (!gpu.textureId) return AssetApplyResult::Failed;
    }

    if (GetAssetVersion(resource.path) != version) {
        ReleaseAsset<T>(gpu);
        return AssetApplyResult::Stale;
    }

    auto oldGpu = resource.data.gpu;
    resource.data.cpuData = std::move(data);
    resource.data.gpu = gpu;
    resource.reload.loadedVersion = version;
    resource.reload.error.clear();
    resource.state = ResourceState::Ready;
    if (replacing) ReleaseAsset<T>(oldGpu);
    return AssetApplyResult::Applied;
}

template<typename T>
void ResourceManager::ReleaseAsset(AssetGpu<T>& gpu) {
    if constexpr (std::is_same_v<T, Mesh>) {
        if (gpu.vao || gpu.vbo || gpu.ebo) m_renderer.ReleaseMesh(gpu);
    } else {
        if (gpu.textureId) m_renderer.ReleaseTexture(gpu);
    }
}

template<typename T>
void ResourceManager::ScanAssets(bool force) {
    assert(std::this_thread::get_id() == m_mainThread);
    if (m_stopping || m_jobs.IsShuttingDown()) return;
    auto type = m_caches.find(std::type_index(typeid(T)));
    if (type == m_caches.end()) return;

    const auto now = std::chrono::steady_clock::now();
    auto& cache = type->second;
    for (auto it = cache.begin(); it != cache.end();) {
        auto resource = std::static_pointer_cast<Resource<T>>(it->second.lock());
        if (!resource) {
            it = cache.erase(it);
            continue;
        }
        ++it;

        auto& reload = resource->reload;
        if (reload.pending) {
            reload.forcePending |= force;
            continue;
        }
        const auto version = GetAssetVersion(resource->path);
        const bool retry = reload.retryAt != std::chrono::steady_clock::time_point{} && now >= reload.retryAt;
        if (force || retry || version != reload.checkedVersion) {
            if (force || version != reload.checkedVersion) reload.retries = 0;
            QueueAsset(resource, version, JobPriority::Normal);
        }
    }
}

template<typename T>
void ResourceManager::QueueAsset(const std::shared_ptr<Resource<T>>& resource, AssetFileVersion version, JobPriority priority) {
    if (m_stopping || resource->reload.pending) return;
    const auto generation = resource->reload.generation + 1;
    const auto path = resource->path;
    const std::weak_ptr<Resource<T>> weak = resource;
    auto request = std::make_shared<AssetRequest>();
    request->onInterrupted = [this, weak, generation](bool cancelled) {
        auto asset = weak.lock();
        if (!asset || asset->reload.generation != generation) return;
        asset->reload.pending = false;
        asset->reload.forcePending = false;
        if (cancelled) {
            asset->reload.error = "request cancelled";
            if (asset->state == ResourceState::Loading) asset->state = ResourceState::Failed;
        } else {
            FailAsset(*asset, "preparation interrupted");
        }
    };
    m_assetRequests.push_back(request);
    resource->reload.generation = generation;
    resource->reload.pending = true;
    resource->reload.retryAt = {};
    ++m_inFlight;

    try {
        m_queue.Submit([this, weak, path, version, generation, priority, request] {
            try {
                auto data = std::make_shared<AssetData<T>>();
                const bool current = GetAssetVersion(path) == version;
                const bool prepared = current && version.exists && !version.error && ReadAsset<T>(path, *data);
                const bool changed = !current || GetAssetVersion(path) != version;
                m_queue.PushFinalize([this, weak, data, version, generation, priority, prepared, changed, request] {
                    request->status = AssetRequestStatus::Done;
                    --m_inFlight;
                    auto asset = weak.lock();
                    if (!asset || asset->reload.generation != generation) return;
                    asset->reload.pending = false;
                    if (m_stopping) return;
                    try {
                        CompleteAsset(asset, *data, version, priority, prepared, changed);
                    } catch (...) {
                        FailAsset(*asset, "unexpected finalization failure");
                    }
                });
            } catch (...) {
                request->status = AssetRequestStatus::Interrupted;
            }
        }, priority, [request] { request->status = AssetRequestStatus::Cancelled; });
    } catch (...) {
        request->status = AssetRequestStatus::Interrupted;
    }
}

template<typename T>
void ResourceManager::CompleteAsset(const std::shared_ptr<Resource<T>>& asset, AssetData<T>& data,
    const AssetFileVersion& version, JobPriority priority, bool prepared, bool changed) {
    auto& reload = asset->reload;
    auto latest = GetAssetVersion(asset->path);
    if (std::exchange(reload.forcePending, false) || changed || latest != version) {
        reload.retries = 0;
        QueueAsset(asset, latest, priority);
        return;
    }

    reload.checkedVersion = version;
    if (!prepared) {
        constexpr unsigned maxRetries = 2;
        if ((version.exists || version.error) && reload.retries < maxRetries) {
            ++reload.retries;
            reload.retryAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        }
        FailAsset(*asset, version.exists ? "could not prepare file" : "file unavailable");
        return;
    }

    MGE_PROFILE_SCOPE_N("HotReloadApply");
    switch (ApplyAsset(*asset, data, version)) {
    case AssetApplyResult::Stale:
        reload.retries = 0;
        QueueAsset(asset, GetAssetVersion(asset->path), priority);
        return;
    case AssetApplyResult::Failed:
        FailAsset(*asset, "GPU upload failed");
        return;
    case AssetApplyResult::Applied:
        reload.retries = 0;
        Logger::Info(std::string(std::is_same_v<T, Mesh> ? "Mesh " : "Texture ") + asset->path +
            " [generation " + std::to_string(reload.generation) + "]: applied");
        return;
    }
}

template<typename T>
void ResourceManager::FailAsset(Resource<T>& resource, const char* reason) {
    resource.reload.error = reason;
    if (resource.state == ResourceState::Loading) resource.state = ResourceState::Failed;
    Logger::Error(std::string(std::is_same_v<T, Mesh> ? "Mesh " : "Texture ") + resource.path +
        " [generation " + std::to_string(resource.reload.generation) + "]: " + reason);
}

#endif
