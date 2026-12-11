#pragma once
#include "ecs/components/Hierarchy.hpp"
#include "ecs/components/WorldTransform.hpp"
#include "ecs/systems/HierarchyUtils.hpp"
#include "logger/logger.hpp"
#include "resources/ResourceManager.hpp"
#include "scene/ScenePatchApplier.hpp"
#include "scene/SceneReloadService.hpp"
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>
inline void Check(bool v, const char *text)
{
    if (!v)
        throw std::runtime_error(text);
}
class TestRenderer : public IRenderAdapter
{
  public:
    bool Init() override
    {
        return true;
    }
    void Clear(float, float, float, float) override
    {
    }
    void SwapBuffers() override
    {
    }
    void Shutdown() override
    {
    }
    void DrawMesh(const glm::mat4 &, PrimitiveType, const glm::vec4 &) override
    {
    }
    void SetCamera(const glm::mat4 &, const glm::mat4 &) override
    {
    }
    void ReloadShaders() override
    {
    }
    void DrawLoadedMesh(const GPUMesh &, const GPUTexture &, const GPUShader &, const glm::mat4 &,
                        const glm::vec4 &) override
    {
    }

    GPUMesh UploadMesh(const MeshData &data) override
    {
        CheckThread();
        return {next++, next++, next++, static_cast<int>(data.indices.size())};
    }

    GPUTexture UploadTexture(const TextureData &) override
    {
        CheckThread();
        ++textureUploads;
        return rejectTexture ? GPUTexture{} : GPUTexture{next++};
    }

    GPUShader CompileShader(const std::string &, const std::string &) override
    {
        return {next++, {}};
    }
    void ReleaseShader(GPUShader &shader) override
    {
        shader = {};
    }
    void ReleaseMesh(GPUMesh &mesh) override
    {
        CheckThread();
        mesh = {};
    }
    void ReleaseTexture(GPUTexture &texture) override
    {
        CheckThread();
        ++textureReleases;
        texture = {};
    }

    bool rejectTexture = false;
    int textureUploads = 0;
    int textureReleases = 0;

  private:
    void CheckThread() const
    {
        Check(std::this_thread::get_id() == mainThread, "GPU operation outside the main thread");
    }

    unsigned next = 1;
    const std::thread::id mainThread = std::this_thread::get_id();
};

inline void Register(World &w)
{
    w.RegisterComponent<Transform>();
    w.RegisterComponent<WorldTransform>();
    w.RegisterComponent<Camera>();
    w.RegisterComponent<FreeFlyCameraController>();
    w.RegisterComponent<Tag>();
    w.RegisterComponent<MeshRenderer>();
    w.RegisterComponent<Hierarchy>();
}
inline SceneReload::SceneDocumentPtr Parse(const nlohmann::json &j)
{
    auto parsed = SceneReload::ParseSceneDocument(j.dump());
    if (auto *e = std::get_if<SceneReload::SceneDiagnostic>(&parsed))
        throw std::runtime_error(e->field + e->message);
    return std::get<SceneReload::SceneDocumentPtr>(parsed);
}
inline nlohmann::json Scene()
{
    return nlohmann::json::parse(
        R"({"version":2,"sceneSettings":{"activeCamera":"camera"},"entities":[{"id":"camera","components":{"Transform":{},"Camera":{}}},{"id":"cube","components":{"Transform":{},"MeshRenderer":{"primitive":"Cube"}}}]})");
}
inline void Write(const std::filesystem::path &p, const nlohmann::json &j)
{
    std::ofstream f(p);
    f << j.dump();
}
inline void Pump(ResourceManager &r, JobSystem &j)
{
    for (int i = 0; i < 30 && r.GetLoadsInFlight(); ++i)
    {
        j.WaitIdle();
        r.PumpUploads(100);
    }
    Check(!r.GetLoadsInFlight(), "pending resources");
}
inline bool Apply(SceneReload::SceneDocumentPtr target, SceneReload::SceneInstance &s, World &w,
                  SceneSettings &settings, ResourceManager &r, std::string &error)
{
    auto patch = SceneReload::BuildScenePatch(*s.appliedDocument, target, 1, s.appliedRevision);
    SceneReload::PreparedScenePatch p;
    return SceneReload::ScenePatchApplier::Prepare(patch, s, w, &r, p, error) &&
           SceneReload::ScenePatchApplier::Commit(p, s, w, settings, [] { return true; }, error);
}
