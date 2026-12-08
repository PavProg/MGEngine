#pragma once

#include "SceneDocument.hpp"

#include <cstdint>
#include <vector>

namespace SceneReload {

enum class EntityAction { Create, Remove };
enum class ComponentAction { Add, Remove, Update };
enum class ComponentKind { Transform, Tag, Camera, Controller, MeshRenderer, Hierarchy };

enum class TransformField { Position, Rotation, Scale };
enum class TagField { Name };
enum class CameraField { Projection, FovYDegrees, NearPlane, FarPlane, OrthoSize };
enum class ControllerField { Enabled, MoveSpeed, LookSensitivityDegrees };
enum class MeshRendererField { Primitive, Color, Mesh, Texture, Shader, Tint };
enum class SettingsField { Background, ActiveCamera };

struct PropertyMask {
    std::uint32_t bits = 0;

    template<typename Field>
    void Add(Field field) { bits |= std::uint32_t{1} << static_cast<unsigned>(field); }

    template<typename Field>
    bool Has(Field field) const { return (bits & (std::uint32_t{1} << static_cast<unsigned>(field))) != 0; }

    bool Empty() const { return bits == 0; }
};

struct EntityOperation {
    std::string id;
    EntityAction action;
};

struct ComponentOperation {
    std::string id;
    ComponentKind component;
    ComponentAction action;
    // Only Update uses a mask. Read the values from patch.target->entities.at(id).
    PropertyMask changed;
};

struct ParentOperation {
    std::string id;
    std::optional<std::string> parentId;
};

struct ScenePatch {
    std::uint64_t generation;
    std::uint64_t baseRevision;
    SceneDocumentPtr target;

    // Creation takes the complete description (including parent) from target.
    // Component and parent operations describe only entities retained in both documents.
    std::vector<EntityOperation> entities;
    std::vector<ComponentOperation> components;
    std::vector<ParentOperation> parents;
    PropertyMask settings;

    bool Empty() const {
        return entities.empty() && components.empty() && parents.empty() && settings.Empty();
    }
};

// The initial MVP applier must reject the entire patch if this predicate is false.
bool IsMeshRendererOnlyPatch(const ScenePatch& patch);

// Both documents are normalized snapshots. Target must be non-null.
ScenePatch BuildScenePatch(const SceneDocument& base, SceneDocumentPtr target,
    std::uint64_t generation, std::uint64_t baseRevision);

} // namespace SceneReload
