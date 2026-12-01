#include "ResourceManager.hpp"
#include "render/IRenderAdapter.hpp"
#include "logger/logger.hpp"
#include "ShaderLoader.hpp"
#include <cassert>
#include <stdexcept>
#include <algorithm>

ResourceManager::ResourceManager(IRenderAdapter& renderer, JobSystem& jobs) 
	: m_renderer(renderer), m_jobs(jobs) {
	m_queue.SetJobSystem(&jobs);
}

ResourceManager::~ResourceManager() {
    StopRequests();
    DropPendingUploads();
	ReleasePlaceholders();
	Clear();
}

void ResourceManager::Clear() {
	m_caches.clear();
	Logger::Info("ResourceManager: cleared");
}

void ResourceManager::InitPlaceholders() {
    m_placeholderShader = m_renderer.CompileShader(
        "#version 330 core\nlayout(location=0) in vec3 position; layout(location=2) in vec2 uv; uniform mat4 u_MVP; out vec2 vUV; void main(){vUV=uv;gl_Position=u_MVP*vec4(position,1);}",
        "#version 330 core\nin vec2 vUV; uniform sampler2D u_Texture; uniform vec4 u_Tint; out vec4 color; void main(){color=vec4(1,0,1,1)*u_Tint*texture(u_Texture,vUV);}");
    if (!m_placeholderShader.programId) throw std::runtime_error("Cannot compile fallback shader: " + m_placeholderShader.error);
    Logger::Info("Resource directory: " + std::filesystem::absolute("assets").string());
	// белая текстура 1х1
	TextureData white;
	white.width = 1;
	white.height = 1;
	white.channels = 4;
	white.pixels = { 255, 255, 255, 255 };
	white.filter = TextureFilter::Nearest;
	white.wrap = TextureWrap::Repeat;
	m_placeholderTex = m_renderer.UploadTexture(white);

	MeshData quad;
	quad.vertices = {
		{{-0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}},
		{{ 0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}},
		{{ 0.5f,  0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}},
		{{-0.5f,  0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}},
	};
	quad.indices = { 0, 1, 2, 0, 2, 3 };
	m_placeholderMesh = m_renderer.UploadMesh(quad);

	Logger::Info("ResourceManager: placeholders created");
}

void ResourceManager::ReleasePlaceholders() {
    DrainGpuDisposals();
    if (m_placeholderShader.programId) m_renderer.ReleaseShader(m_placeholderShader);
	if (m_placeholderTex.textureId) m_renderer.ReleaseTexture(m_placeholderTex);
	if (m_placeholderMesh.vao) m_renderer.ReleaseMesh(m_placeholderMesh);
}
void ResourceManager::DrainGpuDisposals() {
    assert(std::this_thread::get_id() == m_mainThread);
    std::vector<GPUShader> shaders;
    std::vector<GPUMesh> meshes;
    std::vector<GPUTexture> textures;
    {
        std::lock_guard<std::mutex> lock(m_gpuDisposals->mutex);
        shaders.swap(m_gpuDisposals->pending);
        meshes.swap(m_gpuDisposals->meshes);
        textures.swap(m_gpuDisposals->textures);
    }
    for (auto& gpu : shaders) m_renderer.ReleaseShader(gpu);
    for (auto& gpu : meshes) ReleaseAsset<Mesh>(gpu);
    for (auto& gpu : textures) ReleaseAsset<Texture>(gpu);
}
void ResourceManager::PumpUploads(double budgetMs) {
    assert(std::this_thread::get_id() == m_mainThread);
    DrainGpuDisposals();
    FinishShaderFailures();
    if (!m_stopping) m_queue.Pump(budgetMs);
    FinishShaderFailures();
    FinishAssetRequests();
}
void ResourceManager::StopRequests() {
    assert(std::this_thread::get_id() == m_mainThread);
    m_stopping = true;
}
void ResourceManager::DropPendingUploads() {
    assert(std::this_thread::get_id() == m_mainThread);
    m_jobs.WaitIdle();
    m_queue.DropPendingFinalizers();
    m_shaderRequests.clear();
    for (const auto& request : m_assetRequests) {
        if (request->status != AssetRequestStatus::Done) request->onInterrupted(true);
    }
    m_assetRequests.clear();
    m_inFlight = 0;
    for (auto& entry : m_caches[std::type_index(typeid(ShaderProgram))]) {
        if (auto ptr = entry.second.lock()) {
            auto r = std::static_pointer_cast<Resource<ShaderProgram>>(ptr);
            r->data.pending = false;
            if (r->state == ResourceState::Loading) {
                r->data.error = "Shader request cancelled: " + r->path;
                r->state = ResourceState::Failed;
            }
        }
    }
    DrainGpuDisposals();
}

AssetFileVersion ResourceManager::GetAssetVersion(const std::string& path) {
    AssetFileVersion version;
    version.exists = std::filesystem::is_regular_file(path, version.error);
    if (version.error == std::errc::no_such_file_or_directory || version.error == std::errc::not_a_directory) {
        version.error.clear();
    }
    if (!version.exists) return version;
    version.modified = std::filesystem::last_write_time(path, version.error);
    if (!version.error) version.size = std::filesystem::file_size(path, version.error);
    return version;
}

void ResourceManager::ReloadModifiedTextures(bool force) {
    ScanAssets<Texture>(force);
}

void ResourceManager::ReloadModifiedMeshes(bool force) {
    ScanAssets<Mesh>(force);
}

void ResourceManager::FinishAssetRequests() {
    const auto done = std::remove_if(m_assetRequests.begin(), m_assetRequests.end(), [this](const auto& request) {
        const auto status = request->status.load();
        if (status == AssetRequestStatus::Running) return false;
        if (status != AssetRequestStatus::Done) {
            --m_inFlight;
            request->onInterrupted(status == AssetRequestStatus::Cancelled);
        }
        return true;
    });
    m_assetRequests.erase(done, m_assetRequests.end());
}
std::shared_ptr<Resource<ShaderProgram>> ResourceManager::LoadShader(const std::string& path, JobPriority priority, bool async) {
    assert(std::this_thread::get_id() == m_mainThread);
    if (m_stopping) return nullptr;
    auto& cache = m_caches[std::type_index(typeid(ShaderProgram))];
    if (auto alive = cache[path].lock()) return std::static_pointer_cast<Resource<ShaderProgram>>(alive);
    if (!m_placeholderShader.programId) throw std::logic_error("InitPlaceholders must precede shader requests");
    auto disposals = m_gpuDisposals;
    auto r = std::shared_ptr<Resource<ShaderProgram>>(new Resource<ShaderProgram>, [disposals](auto* p) {
        if (p->data.ownsGpu && p->data.gpu.programId) {
            std::lock_guard<std::mutex> lock(disposals->mutex);
            disposals->pending.push_back(std::move(p->data.gpu));
        }
        delete p;
    });
    r->path = path; r->state = ResourceState::Loading; r->data.gpu = m_placeholderShader;
    cache[path] = r;
    if (async) QueueShader(r, priority);
    else {
        auto read = ShaderLoader::ReadSources(path);
        r->data.checkedVersion = read.version;
        if (read.changed) QueueShader(r, priority);
        else {
            GPUShader gpu;
            if (read.error.empty()) {
                MGE_PROFILE_SCOPE_N("ShaderCompile");
                gpu = m_renderer.CompileShader(read.sources.vertex, read.sources.fragment);
                if (!gpu.programId) read.error = "Compile failed: " + path + ": " + gpu.error;
            }
            if (!read.error.empty()) { r->data.error = read.error; r->state = ResourceState::Failed; }
            else {
                r->data.gpu = std::move(gpu); r->data.ownsGpu = true;
                r->data.sources = std::move(read.sources); r->data.loadedVersion = read.version;
                r->state = ResourceState::Ready;
            }
        }
    }
    return r;
}
void ResourceManager::QueueShader(const std::shared_ptr<Resource<ShaderProgram>>& resource, JobPriority priority) {
    assert(std::this_thread::get_id() == m_mainThread);
    if (m_stopping || resource->data.pending) return;
    const auto serial = resource->data.request + 1;
    const auto path = resource->path;
    std::weak_ptr<Resource<ShaderProgram>> weak = resource;
    auto request = std::make_shared<ShaderRequest>();
    request->resource = weak;
    request->serial = serial;
    m_shaderRequests.push_back(request);
    resource->data.request = serial;
    resource->data.pending = true;
    ++m_inFlight;
    try {
    m_queue.Submit([this, weak, path, serial, priority, request] {
        try {
        auto read = std::make_shared<ShaderLoader::ReadResult>(ShaderLoader::ReadSources(path));
        m_queue.PushFinalize([this, weak, read, serial, priority, request] {
            request->status = ShaderRequestStatus::Done;
            --m_inFlight;
            auto r = weak.lock();
            if (!r || r->data.request != serial) return;
            r->data.pending = false;
            if (m_stopping) { FailShader(r, "Shader request cancelled"); return; }
            try {
            if (read->changed || ShaderLoader::GetVersion(r->path) != read->version) {
                QueueShader(r, priority); return;
            }
            r->data.checkedVersion = read->version;
            GPUShader gpu;
            if (read->error.empty()) {
                MGE_PROFILE_SCOPE_N("ShaderCompile");
                MGE_PROFILE_TEXT(r->path.c_str(), r->path.size());
                try { gpu = m_renderer.CompileShader(read->sources.vertex, read->sources.fragment); }
                catch (const std::exception& e) { read->error = e.what(); }
                if (!gpu.programId && read->error.empty()) read->error = "Compile failed: " + gpu.error;
            }
            if (ShaderLoader::GetVersion(r->path) != read->version) {
                if (gpu.programId) m_renderer.ReleaseShader(gpu);
                QueueShader(r, priority); return;
            }
            if (!read->error.empty()) {
                auto error = r->path + ": " + read->error;
                if (r->data.ownsGpu) r->data.reloadError = error;
                else { r->data.error = error; r->state = ResourceState::Failed; }
                Logger::Error(error); return;
            }
            MGE_PROFILE_SCOPE_N("ShaderReloadApply");
            if (r->data.ownsGpu) m_renderer.ReleaseShader(r->data.gpu);
            r->data.gpu = std::move(gpu); r->data.ownsGpu = true;
            r->data.sources = std::move(read->sources); r->data.loadedVersion = read->version;
            r->data.error.clear(); r->data.reloadError.clear(); r->state = ResourceState::Ready;
            } catch (const std::exception& e) { FailShader(r, e.what()); }
            catch (...) { FailShader(r, "Unknown shader finalization exception"); }
        });
        } catch (...) {
            request->exception = std::current_exception();
            request->status = ShaderRequestStatus::Failed;
        }
    }, priority, [request] { request->status = ShaderRequestStatus::Cancelled; });
    } catch (...) {
        request->exception = std::current_exception();
        request->status = ShaderRequestStatus::Failed;
    }
    FinishShaderFailures();
}
void ResourceManager::ReloadModifiedShaders() {
    assert(std::this_thread::get_id() == m_mainThread);
    if (m_stopping) return;
    for (auto& entry : m_caches[std::type_index(typeid(ShaderProgram))]) {
        if (auto alive = entry.second.lock()) {
            auto r = std::static_pointer_cast<Resource<ShaderProgram>>(alive);
            if (!r->data.pending && ShaderLoader::GetVersion(r->path) != r->data.checkedVersion)
                QueueShader(r, JobPriority::Normal);
        }
    }
}
void ResourceManager::FailShader(const std::shared_ptr<Resource<ShaderProgram>>& resource, const std::string& reason) {
    resource->data.pending = false;
    const auto message = resource->path + ": " + reason;
    if (resource->data.ownsGpu) resource->data.reloadError = message;
    else {
        resource->data.error = message;
        resource->state = ResourceState::Failed;
    }
    Logger::Error(message);
}

void ResourceManager::FinishShaderFailures() {
    for (const auto& request : m_shaderRequests) {
        const auto status = request->status.load();
        if (status != ShaderRequestStatus::Failed && status != ShaderRequestStatus::Cancelled) continue;
        request->status = ShaderRequestStatus::Done;
        --m_inFlight;
        auto resource = request->resource.lock();
        if (!resource || resource->data.request != request->serial) continue;
        std::string reason = "Shader request cancelled";
        if (request->exception) {
            try { std::rethrow_exception(request->exception); }
            catch (const std::exception& e) { reason = e.what(); }
            catch (...) { reason = "Unknown shader read exception"; }
        }
        FailShader(resource, reason);
    }
    m_shaderRequests.erase(std::remove_if(m_shaderRequests.begin(), m_shaderRequests.end(),
        [](const auto& request) { return request->status == ShaderRequestStatus::Done; }), m_shaderRequests.end());
}
