#include "resources/ResourceManager.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class TestRenderer : public IRenderAdapter {
public:
    bool Init() override { return true; }
    void Clear(float, float, float, float) override {}
    void SwapBuffers() override {}
    void Shutdown() override {}
    void DrawMesh(const glm::mat4&, PrimitiveType, const glm::vec4&) override {}
    void SetCamera(const glm::mat4&, const glm::mat4&) override {}
    void ReloadShaders() override {}
    void DrawLoadedMesh(const GPUMesh&, const GPUTexture&, const GPUShader&, const glm::mat4&, const glm::vec4&) override {}

    GPUMesh UploadMesh(const MeshData& data) override {
        CheckThread();
        return {next++, next++, next++, static_cast<int>(data.indices.size())};
    }

    GPUTexture UploadTexture(const TextureData&) override {
        CheckThread();
        ++textureUploads;
        return rejectTexture ? GPUTexture{} : GPUTexture{next++};
    }

    GPUShader CompileShader(const std::string&, const std::string&) override { return {next++, {}}; }
    void ReleaseShader(GPUShader& shader) override { shader = {}; }
    void ReleaseMesh(GPUMesh& mesh) override { CheckThread(); mesh = {}; }
    void ReleaseTexture(GPUTexture& texture) override { CheckThread(); ++textureReleases; texture = {}; }

    bool rejectTexture = false;
    int textureUploads = 0;
    int textureReleases = 0;

private:
    void CheckThread() const {
        Check(std::this_thread::get_id() == mainThread, "GPU operation outside the main thread");
    }

    unsigned next = 1;
    const std::thread::id mainThread = std::this_thread::get_id();
};

struct Fixtures {
    const std::filesystem::path directory = std::filesystem::temp_directory_path() /
        ("mge-asset-reload-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    Fixtures() { Check(std::filesystem::create_directory(directory), "Fixture directory already exists"); }
    ~Fixtures() {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }

    std::string Path(const char* name) const { return (directory / name).string(); }
};

void Write(const std::string& path, const std::string& data) {
    std::ofstream output(path, std::ios::binary);
    output << data;
    output.close();
    Check(static_cast<bool>(output), "Could not write fixture");
}

void WriteTexture(const std::string& path, char red) {
    Write(path, std::string("P6\n1 1\n255\n") + red + char(0) + char(0));
}

void Pump(ResourceManager& resources, JobSystem& jobs) {
    for (int i = 0; i < 20 && resources.GetLoadsInFlight(); ++i) {
        jobs.WaitIdle();
        resources.PumpUploads(100);
    }
    Check(resources.GetLoadsInFlight() == 0, "Request count did not settle");
}

void CheckReload() {
    Fixtures fixtures;
    const auto meshPath = fixtures.Path("mesh.obj");
    const auto texturePath = fixtures.Path("texture.ppm");
    Write(meshPath, "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    WriteTexture(texturePath, 20);

    TestRenderer renderer;
    JobSystem jobs;
    jobs.Init(2);
    ResourceManager resources(renderer, jobs);
    resources.InitPlaceholders();

    auto mesh = resources.Load<Mesh>(meshPath);
    auto texture = resources.LoadAsync<Texture>(texturePath);
    Check(mesh && texture, "Initial load failed");
    Check(mesh == resources.LoadAsync<Mesh>(meshPath), "Mesh handle changed");
    Check(texture == resources.LoadAsync<Texture>(texturePath), "Texture handle changed");
    Pump(resources, jobs);
    Check(texture->state == ResourceState::Ready, "Initial texture never became ready");

    const auto meshGpu = mesh->data.gpu.vao;
    const auto textureGpu = texture->data.gpu.textureId;
    Write(meshPath, "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 999\n");
    Write(texturePath, "invalid image");
    resources.ReloadModifiedMeshes();
    resources.ReloadModifiedTextures();
    Pump(resources, jobs);
    Check(mesh->state == ResourceState::Ready && mesh->data.gpu.vao == meshGpu &&
        !mesh->reload.error.empty(), "Invalid OBJ replaced the working mesh");
    Check(texture->state == ResourceState::Ready && texture->data.gpu.textureId == textureGpu &&
        !texture->reload.error.empty(), "Invalid image replaced the working texture");

    std::filesystem::remove(texturePath);
    resources.ReloadModifiedTextures();
    Pump(resources, jobs);
    Check(texture->data.gpu.textureId == textureGpu, "Missing file replaced the working texture");

    Write(meshPath, "v 0 0 0\nv 20 0 0\nv 0 1 0\nf 1 2 3\n");
    std::filesystem::last_write_time(meshPath, mesh->reload.loadedVersion.modified - std::chrono::hours(1));
    resources.ReloadModifiedMeshes();
    Pump(resources, jobs);
    Check(mesh->data.gpu.vao != meshGpu && mesh->reload.error.empty(), "Mesh with an older timestamp was ignored");

    WriteTexture(texturePath, 50);
    const auto firstSave = std::filesystem::last_write_time(texturePath);
    resources.ReloadModifiedTextures();
    jobs.WaitIdle();
    const auto startingGeneration = texture->reload.generation;
    resources.ReloadModifiedTextures();
    Check(texture->reload.generation == startingGeneration, "Duplicate texture request queued");
    WriteTexture(texturePath, 100);
    std::filesystem::last_write_time(texturePath, firstSave + std::chrono::minutes(5));
    const auto uploadsBefore = renderer.textureUploads;
    Pump(resources, jobs);
    Check(renderer.textureUploads == uploadsBefore + 1 && !texture->data.cpuData.pixels.empty() &&
        texture->data.cpuData.pixels[0] == 100,
        "Stale image was uploaded or the latest image was dropped");

    const auto newestGpu = texture->data.gpu.textureId;
    const auto newestVersion = texture->reload.loadedVersion;
    renderer.rejectTexture = true;
    resources.ReloadModifiedTextures(true);
    Pump(resources, jobs);
    Check(texture->data.gpu.textureId == newestGpu && texture->reload.loadedVersion == newestVersion &&
        texture->state == ResourceState::Ready && !texture->reload.error.empty(), "Failed GPU upload replaced the texture");

    renderer.rejectTexture = false;
    resources.ReloadModifiedTextures(true);
    Pump(resources, jobs);
    Check(texture->data.gpu.textureId != newestGpu && texture->reload.error.empty(), "Forced retry did not recover");

    const auto newPath = fixtures.Path("added.ppm");
    auto added = resources.LoadAsync<Texture>(newPath);
    const auto fallback = added->data.gpu.textureId;
    Pump(resources, jobs);
    Check(added->state == ResourceState::Failed && added->data.gpu.textureId == fallback,
        "Missing asset did not preserve the fallback");
    WriteTexture(newPath, 120);
    resources.ReloadModifiedTextures();
    Pump(resources, jobs);
    Check(added->state == ResourceState::Ready && added->data.gpu.textureId != fallback,
        "New file did not replace the fallback");

    const auto orphanPath = fixtures.Path("orphan.ppm");
    WriteTexture(orphanPath, 80);
    auto orphan = resources.LoadAsync<Texture>(orphanPath);
    const auto beforeOrphan = renderer.textureUploads;
    orphan.reset();
    Pump(resources, jobs);
    Check(renderer.textureUploads == beforeOrphan, "Expired resource was uploaded");

    const auto releasedBefore = renderer.textureReleases;
    std::thread release([asset = std::move(texture)]() mutable { asset.reset(); });
    release.join();
    Check(renderer.textureReleases == releasedBefore, "Texture was released on the worker");
    resources.PumpUploads(100);
    Check(renderer.textureReleases == releasedBefore + 1, "Deferred release was lost");
}

void CheckCancellation() {
    TestRenderer renderer;
    JobSystem jobs;
    jobs.Init(0);
    ResourceManager resources(renderer, jobs);
    resources.InitPlaceholders();
    Fixtures fixtures;
    auto asset = resources.LoadAsync<Texture>(fixtures.Path("pending.ppm"));
    resources.StopRequests();
    jobs.Shutdown();
    resources.DropPendingUploads();
    Check(asset->state == ResourceState::Failed && !asset->reload.pending &&
        resources.GetLoadsInFlight() == 0 && resources.GetPendingFinalizers() == 0, "Pending asset survived shutdown");
}
}

int main() {
    try {
        CheckReload();
        CheckCancellation();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
