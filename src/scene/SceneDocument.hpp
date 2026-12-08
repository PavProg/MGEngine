#pragma once

#include "ecs/components/Camera.hpp"
#include "ecs/components/FreeFlyCameraController.hpp"
#include "ecs/components/Tag.hpp"
#include "ecs/components/Transform.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

enum class PrimitiveType;

namespace SceneReload {

enum class SceneStage { Read, Json, Schema, Cancelled, Internal };

struct SceneDiagnostic {
    SceneStage stage;
    std::string entityId;
    std::string field;
    std::string message;
};

struct MeshRendererDescription {
    MeshRendererDescription();

    PrimitiveType primitiveType;
    glm::vec4 color;
    glm::vec4 tint;
    std::string mesh;
    std::string texture;
    std::string shader;
};

struct EntityDescription {
    std::string id;
    std::optional<std::string> parentId;
    std::optional<Transform> transform;
    std::optional<Tag> tag;
    std::optional<Camera> camera;
    std::optional<FreeFlyCameraController> controller;
    std::optional<MeshRendererDescription> meshRenderer;
    // Present explicitly in the file or required by an incident parent link.
    bool hierarchy = false;
};

struct SceneDocument {
    SceneDocument();

    int version = 2;
    glm::vec4 background;
    std::string activeCameraId;
    std::map<std::string, EntityDescription, std::less<>> entities;
};

using SceneDocumentPtr = std::shared_ptr<const SceneDocument>;
using ParseSceneResult = std::variant<SceneDocumentPtr, SceneDiagnostic>;

// The version 2 loader can use this same document to initialize ECS and seed the diff.
// Paths are kept as written and resolved by the existing resource loader at launch.
ParseSceneResult ParseSceneDocument(std::string_view bytes);

} // namespace SceneReload
