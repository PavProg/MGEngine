#include "SceneReloadTestSupport.hpp"
#include "scene/sceneLoader.hpp"
int main()
{
    Logger::Init("scene-reload-tests.log");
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
    auto json = Scene();
    auto path = std::filesystem::temp_directory_path() /
                ("mge-scene-apply-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    Write(path, json);
    Check(SceneReload::LoadSceneInstance(path.string(), world, settings, &resources, instance, error),
          "initial load");
    {
        World legacy;
        Register(legacy);
        SceneSettings legacySettings;
        Check(SceneLoader::Load("assets/scenes/test_scene.json", legacy, legacySettings, &resources, false),
              "legacy benchmark load");
        Check(legacySettings.activeCamera.IsNull(), "benchmark inserted camera");
        World normal;
        Register(normal);
        Check(SceneLoader::Load("assets/scenes/test_scene.json", normal, legacySettings, &resources, true),
              "legacy load");
        Check(normal.IsAlive(legacySettings.activeCamera), "legacy camera missing");
    }
    auto camera = instance.entities.at("camera");
    auto cube = instance.entities.at("cube");
    world.GetComponent<Transform>(camera).position = {7, 8, 9};
    json["entities"][0]["components"]["Transform"]["scale"] = {2, 2, 2};
    Check(Apply(Parse(json), instance, world, settings, resources, error), "scale apply");
    Check(world.GetComponent<Transform>(camera).position == glm::vec3(7, 8, 9), "camera position reset");
    json["entities"][1]["components"]["Tag"] = {{"name", "new tag"}};
    Check(Apply(Parse(json), instance, world, settings, resources, error), "add component");
    Check(world.GetComponent<Tag>(cube).name == "new tag", "tag missing");
    json["entities"].push_back(
        {{"id", "child"}, {"parent", "cube"}, {"components", {{"Transform", nlohmann::json::object()}}}});
    Check(Apply(Parse(json), instance, world, settings, resources, error), "create child");
    Entity child = instance.entities.at("child");
    Check(world.GetComponent<Hierarchy>(child).parent == cube, "parent link");
    {
        auto reversed = json;
        reversed["entities"][1]["parent"] = "child";
        reversed["entities"][2].erase("parent");
        Check(Apply(Parse(reversed), instance, world, settings, resources, error), "reverse parent relation");
        Check(world.GetComponent<Hierarchy>(cube).parent == child, "parent reversal failed");
        Check(Apply(Parse(json), instance, world, settings, resources, error), "restore parent relation");
    }
    json["entities"][1]["components"].erase("Tag");
    Check(Apply(Parse(json), instance, world, settings, resources, error), "remove component");
    Check(!world.HasComponent<Tag>(cube), "Tag not removed");
    Entity runtime = world.CreateEntity();
    HierarchyUtils::SetParent(world, runtime, cube);
    auto removal = json;
    removal["entities"].erase(1);
    removal["entities"][1].erase("parent");
    auto revision = instance.appliedRevision;
    Check(!Apply(Parse(removal), instance, world, settings, resources, error), "runtime child accepted");
    Check(instance.appliedRevision == revision && world.IsAlive(cube), "partial remove");
    HierarchyUtils::SetParent(world, runtime, NULL_ENTITY);
    Check(Apply(Parse(removal), instance, world, settings, resources, error), "parent removal");
    Check(world.IsAlive(child) && world.IsAlive(runtime) && !world.IsAlive(cube), "wrong entity removed");
    json = removal;
    {
        auto resourceTarget = json;
        auto texturePath = path.string() + ".ppm";
        resourceTarget["entities"][1]["components"]["MeshRenderer"] = {
            {"mesh", "assets/models/camera_demo.obj"},
            {"texture", texturePath},
            {"shader", "assets/shaders/model"}};
        auto second = resourceTarget["entities"][1];
        second["id"] = "secondModel";
        second["components"]["MeshRenderer"]["texture"] = "assets/textures/camera_demo.png";
        resourceTarget["entities"].push_back(second);
        auto resourceDoc = Parse(resourceTarget);
        auto rp =
            SceneReload::BuildScenePatch(*instance.appliedDocument, resourceDoc, 3, instance.appliedRevision);
        SceneReload::PreparedScenePatch waiting;
        Check(SceneReload::ScenePatchApplier::Prepare(rp, instance, world, &resources, waiting, error),
              "prepare resources");
        Check(SceneReload::ScenePatchApplier::Poll(waiting, error) == SceneReload::PrepareStatus::Waiting,
              "expected Loading");
        Check(!SceneReload::ScenePatchApplier::Commit(
                  waiting, instance, world, settings, [] { return true; }, error),
              "committed Loading");
        Check(!world.HasComponent<MeshRenderer>(child), "partial component addition");
        Pump(resources, jobs);
        Check(SceneReload::ScenePatchApplier::Poll(waiting, error) == SceneReload::PrepareStatus::Failed,
              "expected missing texture failure");
        Check(!world.HasComponent<MeshRenderer>(child), "failed resource changed scene");
        Check(!instance.entities.count("secondModel"), "partial entity creation");
        waiting.resources.clear();
        {
            std::ofstream f(texturePath, std::ios::binary);
            f << "P6\n1 1\n255\n" << char(255) << char(0) << char(0);
        }
        Check(SceneReload::ScenePatchApplier::Prepare(rp, instance, world, &resources, waiting, error),
              "retry same document");
        Pump(resources, jobs);
        Check(SceneReload::ScenePatchApplier::Commit(
                  waiting, instance, world, settings, [] { return true; }, error),
              error.c_str());
        Check(world.HasComponent<MeshRenderer>(child), "resource recovery failed");
        std::filesystem::remove(texturePath);
        json = resourceTarget;
    }

    {
        auto switched = json;
        switched["entities"].push_back(
            {{"id", "newCamera"},
             {"components",
              {{"Transform", nlohmann::json::object()}, {"Camera", nlohmann::json::object()}}}});
        switched["sceneSettings"]["activeCamera"] = "newCamera";
        switched["sceneSettings"]["background"] = {.1, .2, .3, 1};
        Check(Apply(Parse(switched), instance, world, settings, resources, error), "switch camera");
        Check(settings.activeCamera == instance.entities.at("newCamera"), "camera selection not updated");
        Check(settings.background == glm::vec4(.1, .2, .3, 1), "background not updated");
        json = switched;
    }
    auto target = Parse(json);
    auto patch = SceneReload::BuildScenePatch(*instance.appliedDocument, target, 2, instance.appliedRevision);
    SceneReload::PreparedScenePatch prepared;
    Check(SceneReload::ScenePatchApplier::Prepare(patch, instance, world, &resources, prepared, error),
          "prepare");
    Check(!SceneReload::ScenePatchApplier::Commit(
              prepared, instance, world, settings, [] { return false; }, error),
          "stale commit");
    world.DestroyEntity(child);
    Entity recycled = world.CreateEntity();
    Check(!Apply(target, instance, world, settings, resources, error) && world.IsAlive(recycled),
          "dead entity restored");
    std::filesystem::remove(path);
}
