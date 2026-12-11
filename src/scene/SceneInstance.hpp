#pragma once
#include "SceneDocument.hpp"
#include "ecs/Entity.hpp"
#include <filesystem>
namespace SceneReload
{
struct SceneInstance
{
    std::filesystem::path path;
    std::map<std::string, Entity, std::less<>> entities;
    SceneDocumentPtr appliedDocument;
    std::uint64_t appliedRevision = 0;
};
} // namespace SceneReload
