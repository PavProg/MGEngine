#pragma once
#include "SceneInstance.hpp"
#include "ScenePatch.hpp"
#include "SceneSettings.hpp"
#include "ecs/World.hpp"
#include "ecs/components/MeshRenderer.hpp"
#include <functional>
class ResourceManager;
namespace SceneReload
{
enum class PrepareStatus
{
    Waiting,
    Ready,
    Failed
};
struct PreparedScenePatch
{
    ScenePatch patch;
    std::map<std::string, MeshRenderer, std::less<>> resources;
};
// Main-thread API; patches must come from BuildScenePatch with validated documents.
// Commit rejects expected errors before writing. Allocation failure is not rolled back.
class ScenePatchApplier
{
  public:
    static bool Prepare(const ScenePatch &, const SceneInstance &, World &, ResourceManager *,
                        PreparedScenePatch &, std::string &);
    static PrepareStatus Poll(const PreparedScenePatch &, std::string &);
    static bool Commit(const PreparedScenePatch &, SceneInstance &, World &, SceneSettings &,
                       const std::function<bool()> &isCurrent, std::string &, bool initial = false);
};
bool LoadSceneInstance(const std::string &, World &, SceneSettings &, ResourceManager *, SceneInstance &,
                       std::string &);
} // namespace SceneReload
