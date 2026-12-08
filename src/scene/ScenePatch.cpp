#include "ScenePatch.hpp"

#include "core/profiler.hpp"

#include <algorithm>
#include <cassert>
#include <utility>

namespace SceneReload {
namespace {

template<typename Field, typename Value>
void Compare(PropertyMask& mask, Field field, const Value& before, const Value& after) {
    if (before != after) mask.Add(field);
}

PropertyMask Diff(const Transform& before, const Transform& after) {
    PropertyMask mask;
    Compare(mask, TransformField::Position, before.position, after.position);
    Compare(mask, TransformField::Rotation, before.rotation, after.rotation);
    Compare(mask, TransformField::Scale, before.scale, after.scale);
    return mask;
}

PropertyMask Diff(const Tag& before, const Tag& after) {
    PropertyMask mask;
    Compare(mask, TagField::Name, before.name, after.name);
    return mask;
}

PropertyMask Diff(const Camera& before, const Camera& after) {
    PropertyMask mask;
    Compare(mask, CameraField::Projection, before.projection, after.projection);
    Compare(mask, CameraField::FovYDegrees, before.fovYDegrees, after.fovYDegrees);
    Compare(mask, CameraField::NearPlane, before.nearPlane, after.nearPlane);
    Compare(mask, CameraField::FarPlane, before.farPlane, after.farPlane);
    Compare(mask, CameraField::OrthoSize, before.orthoSize, after.orthoSize);
    return mask;
}

PropertyMask Diff(const FreeFlyCameraController& before, const FreeFlyCameraController& after) {
    PropertyMask mask;
    Compare(mask, ControllerField::Enabled, before.enabled, after.enabled);
    Compare(mask, ControllerField::MoveSpeed, before.moveSpeed, after.moveSpeed);
    Compare(mask, ControllerField::LookSensitivityDegrees,
        before.lookSensitivityDegrees, after.lookSensitivityDegrees);
    return mask;
}

PropertyMask Diff(const MeshRendererDescription& before, const MeshRendererDescription& after) {
    PropertyMask mask;
    Compare(mask, MeshRendererField::Primitive, before.primitiveType, after.primitiveType);
    Compare(mask, MeshRendererField::Color, before.color, after.color);
    Compare(mask, MeshRendererField::Mesh, before.mesh, after.mesh);
    Compare(mask, MeshRendererField::Texture, before.texture, after.texture);
    Compare(mask, MeshRendererField::Shader, before.shader, after.shader);
    Compare(mask, MeshRendererField::Tint, before.tint, after.tint);
    return mask;
}

template<typename T>
void DiffComponent(ScenePatch& patch, const std::string& id, ComponentKind kind,
    const std::optional<T>& before, const std::optional<T>& after) {
    if (before.has_value() != after.has_value()) {
        patch.components.push_back({id, kind, after ? ComponentAction::Add : ComponentAction::Remove, {}});
    } else if (before) {
        const auto changed = Diff(*before, *after);
        if (!changed.Empty()) patch.components.push_back({id, kind, ComponentAction::Update, changed});
    }
}

void DiffEntity(ScenePatch& patch, const std::string& id,
    const EntityDescription& before, const EntityDescription& after) {
    DiffComponent(patch, id, ComponentKind::Transform, before.transform, after.transform);
    DiffComponent(patch, id, ComponentKind::Tag, before.tag, after.tag);
    DiffComponent(patch, id, ComponentKind::Camera, before.camera, after.camera);
    DiffComponent(patch, id, ComponentKind::Controller, before.controller, after.controller);
    DiffComponent(patch, id, ComponentKind::MeshRenderer, before.meshRenderer, after.meshRenderer);
    if (before.hierarchy != after.hierarchy) {
        patch.components.push_back({id, ComponentKind::Hierarchy,
            after.hierarchy ? ComponentAction::Add : ComponentAction::Remove, {}});
    }
    if (before.parentId != after.parentId) patch.parents.push_back({id, after.parentId});
}

} // namespace

bool IsMeshRendererOnlyPatch(const ScenePatch& patch) {
    return patch.entities.empty() && patch.parents.empty() && patch.settings.Empty() &&
        std::all_of(patch.components.begin(), patch.components.end(), [](const ComponentOperation& operation) {
            return operation.component == ComponentKind::MeshRenderer && operation.action == ComponentAction::Update;
        });
}

ScenePatch BuildScenePatch(const SceneDocument& base, SceneDocumentPtr target,
    std::uint64_t generation, std::uint64_t baseRevision) {
    MGE_PROFILE_SCOPE_N("SceneDiff");
    assert(target);
    ScenePatch patch{generation, baseRevision, std::move(target), {}, {}, {}, {}};
    Compare(patch.settings, SettingsField::Background, base.background, patch.target->background);
    Compare(patch.settings, SettingsField::ActiveCamera, base.activeCameraId, patch.target->activeCameraId);

    // Merge the two ordered ID tables so all op lists have a deterministic order.
    auto before = base.entities.begin();
    auto after = patch.target->entities.begin();
    while (before != base.entities.end() && after != patch.target->entities.end()) {
        if (before->first < after->first) {
            patch.entities.push_back({before->first, EntityAction::Remove});
            ++before;
        } else if (after->first < before->first) {
            patch.entities.push_back({after->first, EntityAction::Create});
            ++after;
        } else {
            DiffEntity(patch, before->first, before->second, after->second);
            ++before;
            ++after;
        }
    }
    for (; before != base.entities.end(); ++before) patch.entities.push_back({before->first, EntityAction::Remove});
    for (; after != patch.target->entities.end(); ++after) patch.entities.push_back({after->first, EntityAction::Create});
    return patch;
}

} // namespace SceneReload
