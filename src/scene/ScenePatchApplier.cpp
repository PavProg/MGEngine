#include "ScenePatchApplier.hpp"
#include "core/profiler.hpp"
#include "ecs/components/Hierarchy.hpp"
#include "ecs/components/WorldTransform.hpp"
#include "ecs/systems/HierarchyUtils.hpp"
#include "resources/ResourceManager.hpp"
#include <algorithm>
#include <fstream>
#include <sstream>
namespace SceneReload
{
namespace
{
bool Validate(const SceneInstance &instance, World &world, std::string &error)
{
    if (world.IsStructureLocked())
    {
        error = "World is locked";
        return false;
    }
    if (!instance.appliedDocument)
    {
        error = "Missing scene baseline";
        return false;
    }
    for (const auto &[id, desc] : instance.appliedDocument->entities)
    {
        auto it = instance.entities.find(id);
        if (it == instance.entities.end() || !world.IsAlive(it->second))
        {
            error = id + ": entity no longer exists";
            return false;
        }
        Entity e = it->second;
        if (world.HasComponent<Transform>(e) != bool(desc.transform))
        {
            error = id + ": Transform changed at runtime";
            return false;
        }
        if (world.HasComponent<Tag>(e) != bool(desc.tag))
        {
            error = id + ": Tag changed at runtime";
            return false;
        }
        if (world.HasComponent<Camera>(e) != bool(desc.camera))
        {
            error = id + ": Camera changed at runtime";
            return false;
        }
        if (world.HasComponent<FreeFlyCameraController>(e) != bool(desc.controller))
        {
            error = id + ": FreeFlyCameraController changed at runtime";
            return false;
        }
        if (world.HasComponent<MeshRenderer>(e) != bool(desc.meshRenderer))
        {
            error = id + ": MeshRenderer changed at runtime";
            return false;
        }
        if (world.HasComponent<Hierarchy>(e) != bool(desc.hierarchy))
        {
            error = id + ": Hierarchy changed at runtime";
            return false;
        }
        if (bool(desc.transform) != world.HasComponent<WorldTransform>(e))
        {
            error = id + ": WorldTransform missing";
            return false;
        }
        const auto *h = world.TryGetComponent<Hierarchy>(e);
        Entity expected = desc.parentId ? instance.entities.at(*desc.parentId) : NULL_ENTITY;
        if ((h ? h->parent : NULL_ENTITY) != expected)
        {
            error = id + ": parent changed at runtime";
            return false;
        }
    }
    return true;
}
template <class T> void Assign(World &world, Entity e, const std::optional<T> &value)
{
    if (value)
    {
        if (auto *current = world.TryGetComponent<T>(e))
            *current = *value;
        else
            world.AddComponent<T>(e, *value);
    }
    else
        world.RemoveComponent<T>(e);
}
void Merge(Transform &value, const Transform &target, PropertyMask mask)
{
    if (mask.Has(TransformField::Position))
        value.position = target.position;
    if (mask.Has(TransformField::Rotation))
        value.rotation = target.rotation;
    if (mask.Has(TransformField::Scale))
        value.scale = target.scale;
}
void Merge(Tag &value, const Tag &target, PropertyMask mask)
{
    if (mask.Has(TagField::Name))
        value.name = target.name;
}
void Merge(Camera &value, const Camera &target, PropertyMask mask)
{
    if (mask.Has(CameraField::Projection))
        value.projection = target.projection;
    if (mask.Has(CameraField::FovYDegrees))
        value.fovYDegrees = target.fovYDegrees;
    if (mask.Has(CameraField::NearPlane))
        value.nearPlane = target.nearPlane;
    if (mask.Has(CameraField::FarPlane))
        value.farPlane = target.farPlane;
    if (mask.Has(CameraField::OrthoSize))
        value.orthoSize = target.orthoSize;
}
void Merge(FreeFlyCameraController &value, const FreeFlyCameraController &target, PropertyMask mask)
{
    if (mask.Has(ControllerField::Enabled))
        value.enabled = target.enabled;
    if (mask.Has(ControllerField::MoveSpeed))
        value.moveSpeed = target.moveSpeed;
    if (mask.Has(ControllerField::LookSensitivityDegrees))
        value.lookSensitivityDegrees = target.lookSensitivityDegrees;
}
MeshRenderer RendererValue(const MeshRendererDescription &d)
{
    MeshRenderer value;
    value.primitiveType = d.primitiveType;
    value.color = d.color;
    value.tint = d.tint;
    return value;
}
void CreateComponents(World &w, Entity e, const EntityDescription &d, const PreparedScenePatch &prepared)
{
    Assign(w, e, d.transform);
    Assign(w, e, d.tag);
    Assign(w, e, d.camera);
    Assign(w, e, d.controller);
    if (d.transform)
        w.AddComponent<WorldTransform>(e, {});
    if (d.hierarchy)
        w.AddComponent<Hierarchy>(e, {});
    if (d.meshRenderer)
        w.AddComponent<MeshRenderer>(e, prepared.resources.at(d.id));
}
} // namespace
bool ScenePatchApplier::Prepare(const ScenePatch &patch, const SceneInstance &instance, World &world,
                                ResourceManager *resources, PreparedScenePatch &prepared, std::string &error)
{
    if (!patch.target || patch.baseRevision != instance.appliedRevision)
    {
        error = "Missing target or stale base revision";
        return false;
    }
    if (!Validate(instance, world, error))
        return false;
    prepared = {patch, {}};
    auto load = [&](const std::string &id, const PropertyMask *mask) {
        const auto &d = *patch.target->entities.at(id).meshRenderer;
        MeshRenderer value = RendererValue(d);
        auto changed = [&](MeshRendererField field) { return !mask || mask->Has(field); };
        if (!d.mesh.empty())
        {
            if (!resources)
            {
                error = id + ": ResourceManager required";
                return false;
            }
            if (changed(MeshRendererField::Mesh))
                value.mesh = resources->LoadAsync<Mesh>(d.mesh);
            if (changed(MeshRendererField::Texture))
                value.texture = resources->LoadAsync<Texture>(d.texture);
            if (changed(MeshRendererField::Shader))
                value.shader = resources->LoadAsync<ShaderProgram>(d.shader);
            if ((changed(MeshRendererField::Mesh) && !value.mesh) ||
                (changed(MeshRendererField::Texture) && !value.texture) ||
                (changed(MeshRendererField::Shader) && !value.shader))
            {
                error = id + ": resource request rejected";
                return false;
            }
        }
        prepared.resources.emplace(id, std::move(value));
        return true;
    };
    for (const auto &op : patch.entities)
        if (op.action == EntityAction::Create && patch.target->entities.at(op.id).meshRenderer)
            if (!load(op.id, nullptr))
                return false;
    for (const auto &op : patch.components)
        if (op.component == ComponentKind::MeshRenderer && op.action != ComponentAction::Remove)
            if (!load(op.id, op.action == ComponentAction::Update ? &op.changed : nullptr))
                return false;
    return true;
}
PrepareStatus ScenePatchApplier::Poll(const PreparedScenePatch &prepared, std::string &error)
{
    bool waiting = false;
    for (const auto &[id, m] : prepared.resources)
    {
        auto check = [&](const auto &r) {
            if (!r)
                return true;
            if (r->state == ResourceState::Failed)
            {
                error = id + ": resource failed: " + r->path;
                return false;
            }
            if (r->state == ResourceState::Loading)
                waiting = true;
            return true;
        };
        if (!check(m.mesh) || !check(m.texture) || !check(m.shader))
            return PrepareStatus::Failed;
    }
    return waiting ? PrepareStatus::Waiting : PrepareStatus::Ready;
}
bool ScenePatchApplier::Commit(const PreparedScenePatch &prepared, SceneInstance &instance, World &world,
                               SceneSettings &settings, const std::function<bool()> &isCurrent,
                               std::string &error, bool initial)
{
    const auto &patch = prepared.patch;
    if (patch.baseRevision != instance.appliedRevision || !isCurrent())
    {
        error = "Stale scene patch";
        return false;
    }
    if (!Validate(instance, world, error) || (!initial && Poll(prepared, error) != PrepareStatus::Ready))
        return false;
    if (!initial && !patch.settings.Has(SettingsField::ActiveCamera))
    {
        if (!world.IsAlive(settings.activeCamera))
        {
            error = "Active camera no longer exists";
            return false;
        }
        for (const auto &[id, e] : instance.entities)
            if (e == settings.activeCamera)
            {
                auto target = patch.target->entities.find(id);
                if (target == patch.target->entities.end() || !target->second.camera ||
                    !target->second.transform)
                {
                    error = id + ": active camera requires a replacement";
                    return false;
                }
            }
    }
    auto ids = instance.entities;
    std::vector<Entity> removed;
    for (const auto &op : patch.entities)
        if (op.action == EntityAction::Remove)
            removed.push_back(ids.at(op.id));
    // Runtime children are not owned by the scene and cannot be deleted with a parent.
    for (const auto &[id, e] : ids)
    {
        bool detach = std::find(removed.begin(), removed.end(), e) != removed.end();
        auto target = patch.target->entities.find(id);
        detach = detach || (target != patch.target->entities.end() && !target->second.hierarchy);
        if (!detach)
            continue;
        if (const auto *h = world.TryGetComponent<Hierarchy>(e))
            for (Entity child : h->children)
            {
                const bool owned = std::any_of(ids.begin(), ids.end(),
                                               [&](const auto &item) { return item.second == child; });
                if (!owned)
                {
                    error = id + ": runtime child prevents hierarchy removal";
                    return false;
                }
            }
    }
    std::vector<std::function<void()>> writes;
    for (const auto &op : patch.components)
    {
        Entity e = ids.at(op.id);
        const auto &d = patch.target->entities.at(op.id);
        switch (op.component)
        {
        case ComponentKind::Transform: {
            auto value = d.transform;
            if (op.action == ComponentAction::Update)
            {
                value = world.GetComponent<Transform>(e);
                Merge(*value, *d.transform, op.changed);
            }
            writes.push_back([&, e, value] {
                Assign(world, e, value);
                if (value && !world.HasComponent<WorldTransform>(e))
                    world.AddComponent<WorldTransform>(e, {});
                if (!value)
                    world.RemoveComponent<WorldTransform>(e);
            });
            break;
        }
        case ComponentKind::Tag: {
            auto value = d.tag;
            if (op.action == ComponentAction::Update)
            {
                value = world.GetComponent<Tag>(e);
                Merge(*value, *d.tag, op.changed);
            }
            writes.push_back([&, e, value] { Assign(world, e, value); });
            break;
        }
        case ComponentKind::Camera: {
            auto value = d.camera;
            if (op.action == ComponentAction::Update)
            {
                value = world.GetComponent<Camera>(e);
                Merge(*value, *d.camera, op.changed);
            }
            writes.push_back([&, e, value] { Assign(world, e, value); });
            break;
        }
        case ComponentKind::Controller: {
            auto value = d.controller;
            if (op.action == ComponentAction::Update)
            {
                value = world.GetComponent<FreeFlyCameraController>(e);
                Merge(*value, *d.controller, op.changed);
            }
            writes.push_back([&, e, value] { Assign(world, e, value); });
            break;
        }
        case ComponentKind::MeshRenderer: {
            std::optional<MeshRenderer> value;
            if (op.action != ComponentAction::Remove)
            {
                value = prepared.resources.at(op.id);
                if (op.action == ComponentAction::Update)
                {
                    value = world.GetComponent<MeshRenderer>(e);
                    const auto &r = prepared.resources.at(op.id);
                    if (op.changed.Has(MeshRendererField::Primitive))
                        value->primitiveType = r.primitiveType;
                    if (op.changed.Has(MeshRendererField::Color))
                        value->color = r.color;
                    if (op.changed.Has(MeshRendererField::Tint))
                        value->tint = r.tint;
                    if (op.changed.Has(MeshRendererField::Mesh))
                        value->mesh = r.mesh;
                    if (op.changed.Has(MeshRendererField::Texture))
                        value->texture = r.texture;
                    if (op.changed.Has(MeshRendererField::Shader))
                        value->shader = r.shader;
                }
            }
            writes.push_back([&, e, value] { Assign(world, e, value); });
            break;
        }
        case ComponentKind::Hierarchy:
            break;
        }
    }
    if (!isCurrent())
    {
        error = "Stale scene patch";
        return false;
    }
    MGE_PROFILE_SCOPE_N("SceneReloadApply");
    std::vector<Entity> created;
    try
    {
        for (const auto &op : patch.entities)
            if (op.action == EntityAction::Create)
            {
                Entity e = world.CreateEntity();
                created.push_back(e);
                ids.emplace(op.id, e);
                CreateComponents(world, e, patch.target->entities.at(op.id), prepared);
            }
    }
    catch (...)
    {
        for (Entity e : created)
            world.DestroyEntity(e);
        throw;
    }
    // Validation leaves no expected failing operations below. Allocation failure is not transactional.
    for (const auto &op : patch.parents)
        HierarchyUtils::SetParent(world, ids.at(op.id), NULL_ENTITY);
    for (Entity e : removed)
        HierarchyUtils::SetParent(world, e, NULL_ENTITY);
    for (auto &write : writes)
        write();
    for (const auto &op : patch.components)
        if (op.component == ComponentKind::Hierarchy)
        {
            if (op.action == ComponentAction::Add)
                world.AddComponent<Hierarchy>(ids.at(op.id), {});
            else
                world.RemoveComponent<Hierarchy>(ids.at(op.id));
        }
    for (const auto &op : patch.parents)
        if (op.parentId)
            HierarchyUtils::SetParent(world, ids.at(op.id), ids.at(*op.parentId));
    for (const auto &op : patch.entities)
        if (op.action == EntityAction::Create)
        {
            const auto &d = patch.target->entities.at(op.id);
            if (d.parentId)
                HierarchyUtils::SetParent(world, ids.at(op.id), ids.at(*d.parentId));
        }
    for (const auto &op : patch.entities)
        if (op.action == EntityAction::Remove)
        {
            world.DestroyEntity(ids.at(op.id));
            ids.erase(op.id);
        }
    if (initial || patch.settings.Has(SettingsField::Background))
        settings.background = patch.target->background;
    if (initial || patch.settings.Has(SettingsField::ActiveCamera))
        settings.activeCamera = ids.at(patch.target->activeCameraId);
    instance.entities = std::move(ids);
    instance.appliedDocument = patch.target;
    ++instance.appliedRevision;
    return true;
}
bool LoadSceneInstance(const std::string &path, World &world, SceneSettings &settings,
                       ResourceManager *resources, SceneInstance &result, std::string &error)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        error = "Cannot open scene: " + path;
        return false;
    }
    std::ostringstream bytes;
    bytes << input.rdbuf();
    auto parsed = ParseSceneDocument(bytes.str());
    if (auto *diagnostic = std::get_if<SceneDiagnostic>(&parsed))
    {
        error = diagnostic->field + ": " + diagnostic->message;
        return false;
    }
    SceneInstance instance;
    instance.path = std::filesystem::absolute(path);
    instance.appliedDocument = std::make_shared<SceneDocument>();
    auto patch = BuildScenePatch(*instance.appliedDocument, std::get<SceneDocumentPtr>(parsed), 0, 0);
    PreparedScenePatch prepared;
    if (!ScenePatchApplier::Prepare(patch, instance, world, resources, prepared, error))
        return false;
    if (!ScenePatchApplier::Commit(prepared, instance, world, settings, [] { return true; }, error, true))
        return false;
    result = std::move(instance);
    return true;
}
} // namespace SceneReload
