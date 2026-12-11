#include "SceneReloadTestSupport.hpp"
int main()
{
    Logger::Init("scene-integration-tests.log");
    TestRenderer renderer;
    JobSystem jobs;
    jobs.Init(2);
    ResourceManager resources(renderer, jobs);
    resources.InitPlaceholders();
    World world;
    Register(world);
    SceneSettings settings;
    SceneReload::SceneInstance instance;
    std::string error;
    auto path = std::filesystem::temp_directory_path() / "mge-scene-integration-test.json";
    auto json = Scene();
    Write(path, json);
    Check(SceneReload::LoadSceneInstance(path.string(), world, settings, &resources, instance, error),
          "load");
    SceneReload::SceneReloadService service(jobs, path);
    auto now = SceneReload::SceneReloadService::Clock::now();
    json["entities"][1]["components"]["MeshRenderer"]["color"] = {0.2, 0.3, 0.4, 1};
    Write(path, json);
    service.Tick(now, instance.appliedDocument, instance.appliedRevision);
    jobs.WaitIdle();
    auto result = service.Tick(now, instance.appliedDocument, instance.appliedRevision);
    Check(bool(result), "no result");
    auto patch = std::get<SceneReload::ScenePatch>(result->outcome);
    SceneReload::PreparedScenePatch p;
    Check(SceneReload::ScenePatchApplier::Prepare(patch, instance, world, &resources, p, error), "prepare");
    Check(SceneReload::ScenePatchApplier::Commit(
              p, instance, world, settings,
              [&] { return service.CanCommit(patch, instance.appliedRevision, now); }, error),
          "commit");
    Check(world.GetComponent<MeshRenderer>(instance.entities.at("cube")).color == glm::vec4(.2, .3, .4, 1),
          "wrong color");
    service.Tick(now + std::chrono::seconds(1), instance.appliedDocument, instance.appliedRevision);
    service.StopRequests();
    jobs.Shutdown();
    resources.StopRequests();
    resources.DropPendingUploads();
    std::filesystem::remove(path);
}
