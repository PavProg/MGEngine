#ifndef RESOURCE_MANAGER_HPP
#define RESOURCE_MANAGER_HPP

#include <memory>
#include <string>
#include <unordered_map>
#include <typeindex>
#include <atomic>

#include "Resource.hpp"
#include "LoadQueue.hpp"
#include "Mesh.hpp"
#include "Texture.hpp"
#include "ShaderProgram.hpp"
#include <thread>
#include <mutex>
#include <vector>
#include <exception>

class IRenderAdapter;


class ResourceManager {
public:
    ResourceManager(IRenderAdapter& renderer, JobSystem& job);
    ~ResourceManager();
    // Resource handles must be released before ResourceManager and the renderer.

    // Возвращает shared_ptr или nullptr при ошибке.
    template<typename T>
    std::shared_ptr<Resource<T>> Load(const std::string& path);

    void Clear();

    IRenderAdapter& GetRenderer() { return m_renderer; }

    void ReloadModifiedShaders();
    void ReloadModifiedTextures(bool force = false);
    void ReloadModifiedMeshes(bool force = false);

    template<typename T>
    std::shared_ptr<Resource<T>> LoadAsync(const std::string& path, JobPriority priority = JobPriority::Normal);

    // async архитектура
    void InitPlaceholders();
    void ReleasePlaceholders();
    
    void PumpUploads(double budgetMs);
    void StopRequests();
    // Waits for readers before discarding their results.
    void DropPendingUploads();

    // Для графиков Tracy и режима замера
    int GetLoadsInFlight() const { return m_inFlight.load(); }
    std::size_t GetPendingFinalizers() { return m_queue.PendingFinalizers(); }
private:
    IRenderAdapter& m_renderer;
    JobSystem& m_jobs;
    const std::thread::id m_mainThread = std::this_thread::get_id();
    bool m_stopping = false;
    struct GpuDisposals {
        std::mutex mutex;
        std::vector<GPUShader> pending;
        std::vector<GPUMesh> meshes;
        std::vector<GPUTexture> textures;
    };
    std::shared_ptr<GpuDisposals> m_gpuDisposals = std::make_shared<GpuDisposals>();
    GPUShader m_placeholderShader;
    std::shared_ptr<Resource<ShaderProgram>> LoadShader(const std::string&, JobPriority, bool);
    void QueueShader(const std::shared_ptr<Resource<ShaderProgram>>&, JobPriority);
    void DrainGpuDisposals();
    enum class ShaderRequestStatus { Running, Failed, Cancelled, Done };
    struct ShaderRequest {
        std::weak_ptr<Resource<ShaderProgram>> resource;
        std::uint64_t serial = 0;
        std::exception_ptr exception;
        std::atomic<ShaderRequestStatus> status{ShaderRequestStatus::Running};
    };
    std::vector<std::shared_ptr<ShaderRequest>> m_shaderRequests;
    void FinishShaderFailures();
    void FailShader(const std::shared_ptr<Resource<ShaderProgram>>&, const std::string&);
    std::atomic<int> m_inFlight{ 0 };   // сколько асинхронных загрузок ещё не дошли до финализатора

    std::unordered_map<
        std::type_index,
        std::unordered_map<std::string, std::weak_ptr<void>>    // weak_ptr<void> - стирание типа = unique_ptr<void, deleter>
    > m_caches;

    LoadQueue m_queue;
    GPUMesh m_placeholderMesh{};
    GPUTexture m_placeholderTex{};

    enum class AssetRequestStatus { Running, Interrupted, Cancelled, Done };
    struct AssetRequest {
        std::atomic<AssetRequestStatus> status{AssetRequestStatus::Running};
        std::function<void(bool)> onInterrupted;
    };
    std::vector<std::shared_ptr<AssetRequest>> m_assetRequests;

    static AssetFileVersion GetAssetVersion(const std::string& path);
    void FinishAssetRequests();
    enum class AssetApplyResult { Applied, Stale, Failed };

    template<typename T> using AssetData = decltype(T::cpuData);
    template<typename T> using AssetGpu = decltype(T::gpu);

    template<typename T>
    std::shared_ptr<Resource<T>> LoadAsset(const std::string& path, JobPriority priority, bool async);
    template<typename T>
    static bool ReadAsset(const std::string& path, AssetData<T>& data);
    template<typename T>
    AssetApplyResult ApplyAsset(Resource<T>& resource, AssetData<T>& data, const AssetFileVersion& version);
    template<typename T>
    void ReleaseAsset(AssetGpu<T>& gpu);
    template<typename T>
    void ScanAssets(bool force);
    template<typename T>
    void QueueAsset(const std::shared_ptr<Resource<T>>& resource, AssetFileVersion version, JobPriority priority);
    template<typename T>
    void CompleteAsset(const std::shared_ptr<Resource<T>>& asset, AssetData<T>& data,
        const AssetFileVersion& version, JobPriority priority, bool prepared, bool changed);
    template<typename T>
    void FailAsset(Resource<T>& resource, const char* reason);
};

#include "ResourceManager.tpp"

#endif
