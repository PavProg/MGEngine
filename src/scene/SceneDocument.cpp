#include "SceneDocument.hpp"

#include "SceneSettings.hpp"
#include "ecs/components/MeshRenderer.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <nlohmann/json.hpp>
#include <utility>
#include <vector>

namespace SceneReload {

MeshRendererDescription::MeshRendererDescription() {
    const MeshRenderer defaults{};
    primitiveType = defaults.primitiveType;
    color = defaults.color;
    tint = defaults.tint;
}

SceneDocument::SceneDocument() : background(SceneSettings{}.background) {}

namespace {
using Json = nlohmann::json;

// One reader records the first schema failure with a path and, where available, the entity id.
struct Reader {
    const Json& value;
    SceneDiagnostic& error;
    std::string path;
    std::string_view id{};

    bool Fail(std::string_view field, std::string message) const {
        error = {SceneStage::Schema, std::string(id), Path(field), std::move(message)};
        return false;
    }

    std::string Path(std::string_view field) const {
        return field.empty() ? path : path + "." + std::string(field);
    }

    Reader Child(std::string_view name, const Json& object) const {
        return {object, error, Path(name), id};
    }

    const Json* Find(std::string_view field) const {
        const auto it = value.find(std::string(field));
        return it == value.end() ? nullptr : &*it;
    }

    bool Fields(std::initializer_list<std::string_view> allowed) const {
        if (!value.is_object()) return Fail({}, "expected an object");
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (std::find(allowed.begin(), allowed.end(), it.key()) == allowed.end()) {
                return Fail(it.key(), "unknown field or component");
            }
        }
        return true;
    }

    bool Text(std::string_view field, std::string& out, bool required = false) const {
        const auto* entry = Find(field);
        if (!entry) return !required || Fail(field, "required string is missing");
        const auto* text = entry->get_ptr<const std::string*>();
        if (!text || (required && (text->empty() || text->find('\0') != std::string::npos))) {
            return Fail(field, required ? "expected a nonempty string without NUL bytes" : "expected a string");
        }
        out = *text;
        return true;
    }

    bool Number(const Json& entry, std::string_view field, float& out) const {
        if (!entry.is_number()) return Fail(field, "expected a number");
        const auto number = entry.get<double>();
        if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
            return Fail(field, "expected a finite float");
        }
        out = static_cast<float>(number);
        return true;
    }

    bool Number(std::string_view field, float& out) const {
        const auto* entry = Find(field);
        return !entry || Number(*entry, field, out);
    }

    template<glm::length_t Size>
    bool Vector(std::string_view field, glm::vec<Size, float>& out) const {
        const auto* entry = Find(field);
        if (!entry) return true;
        if (!entry->is_array() || entry->size() != Size) {
            return Fail(field, "expected an array of " + std::to_string(Size) + " numbers");
        }
        for (glm::length_t i = 0; i < Size; ++i) {
            if (!Number((*entry)[i], field, out[i])) return false;
        }
        return true;
    }

    bool Boolean(std::string_view field, bool& out) const {
        const auto* entry = Find(field);
        if (!entry) return true;
        if (!entry->is_boolean()) return Fail(field, "expected a boolean");
        out = entry->get<bool>();
        return true;
    }
};

bool ReadTransform(const Reader& reader, Transform& result) {
    if (!reader.Fields({"position", "rotation", "scale"}) ||
        !reader.Vector("position", result.position) || !reader.Vector("scale", result.scale)) return false;
    if (!reader.Find("rotation")) return true;

    glm::vec4 wxyz;
    if (!reader.Vector("rotation", wxyz)) return false;
    // Use double for the length even though the engine stores floats.
    auto unit = glm::dvec4(wxyz);
    const double length = glm::length(unit);
    if (length == 0.0) return reader.Fail("rotation", "rotation quaternion cannot be zero");
    unit /= length;
    // The first nonzero coordinate is positive so q and -q compare equally.
    for (glm::length_t i = 0; i < 4; ++i) {
        if (unit[i] == 0.0) continue;
        if (unit[i] < 0.0) unit = -unit;
        break;
    }
    result.rotation = glm::quat(static_cast<float>(unit[0]), static_cast<float>(unit[1]),
        static_cast<float>(unit[2]), static_cast<float>(unit[3]));
    return true;
}

bool ReadCamera(const Reader& reader, Camera& camera) {
    if (!reader.Fields({"projection", "fov", "fovYDegrees", "near", "far", "orthoSize"})) return false;
    std::string projection;
    if (reader.Find("projection")) {
        if (!reader.Text("projection", projection, true)) return false;
        if (projection == "perspective") camera.projection = ProjectionType::Perspective;
        else if (projection == "orthographic") camera.projection = ProjectionType::Orthographic;
        else return reader.Fail("projection", "expected perspective or orthographic");
    }
    if (!reader.Number("fov", camera.fovYDegrees) || !reader.Number("fovYDegrees", camera.fovYDegrees) ||
        !reader.Number("near", camera.nearPlane) || !reader.Number("far", camera.farPlane) ||
        !reader.Number("orthoSize", camera.orthoSize)) return false;

    if (camera.IsValid()) return true;
    if (camera.nearPlane <= 0) return reader.Fail("near", "must be greater than zero");
    if (camera.farPlane <= camera.nearPlane) return reader.Fail("far", "must be greater than near");
    if (camera.orthoSize <= 0) return reader.Fail("orthoSize", "must be greater than zero");
    return reader.Fail(reader.Find("fovYDegrees") ? "fovYDegrees" : "fov", "must be between 0 and 180 degrees");
}

bool ReadController(const Reader& reader, FreeFlyCameraController& controller) {
    if (!reader.Fields({"enabled", "moveSpeed", "lookSensitivityDegrees"}) ||
        !reader.Boolean("enabled", controller.enabled) || !reader.Number("moveSpeed", controller.moveSpeed) ||
        !reader.Number("lookSensitivityDegrees", controller.lookSensitivityDegrees)) return false;
    if (controller.moveSpeed < 0) return reader.Fail("moveSpeed", "must be nonnegative");
    if (controller.lookSensitivityDegrees < 0) return reader.Fail("lookSensitivityDegrees", "must be nonnegative");
    return true;
}

bool HasShaderExtension(std::string_view path) {
    if (path.size() < 5) return false;
    std::string suffix(path.substr(path.size() - 5));
    for (char& c : suffix) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return suffix == ".vert" || suffix == ".frag";
}

bool ReadMeshRenderer(const Reader& reader, MeshRendererDescription& description) {
    if (!reader.Fields({"primitive", "color", "mesh", "texture", "shader", "tint"})) return false;
    if (reader.Find("mesh") || reader.Find("texture") || reader.Find("shader")) {
        if (reader.Find("primitive")) return reader.Fail("primitive", "cannot combine a primitive with model resources");
        if (reader.Find("color")) return reader.Fail("color", "use tint for model resources");
        description.primitiveType = PrimitiveType::None;
        if (!reader.Text("mesh", description.mesh, true) || !reader.Text("texture", description.texture, true) ||
            !reader.Text("shader", description.shader, true) || !reader.Vector("tint", description.tint)) return false;
        return !HasShaderExtension(description.shader) || reader.Fail("shader", "expected a shader base path");
    }

    if (reader.Find("tint")) return reader.Fail("tint", "use color for a primitive");
    if (reader.Find("primitive")) {
        std::string primitive;
        if (!reader.Text("primitive", primitive, true)) return false;
        if (primitive == "Triangle") description.primitiveType = PrimitiveType::Triangle;
        else if (primitive == "Square") description.primitiveType = PrimitiveType::Square;
        else if (primitive == "Cube") description.primitiveType = PrimitiveType::Cube;
        else return reader.Fail("primitive", "expected Triangle, Square or Cube");
    }
    return reader.Vector("color", description.color);
}

bool ReadEntity(Reader reader, EntityDescription& entity) {
    if (!reader.Fields({"id", "parent", "components"}) || !reader.Text("id", entity.id, true)) return false;
    reader.id = entity.id;
    if (reader.Find("parent") && !reader.Text("parent", entity.parentId.emplace(), true)) return false;
    const auto* components = reader.Find("components");
    if (!components) return reader.Fail("components", "required components object is missing");

    const auto fields = reader.Child("components", *components);
    if (!fields.Fields({"Transform", "Tag", "Camera", "FreeFlyCameraController", "MeshRenderer", "Hierarchy"})) return false;
    if (const auto* component = fields.Find("Transform")) {
        if (!ReadTransform(fields.Child("Transform", *component), entity.transform.emplace())) return false;
    }
    if (const auto* component = fields.Find("Tag")) {
        const auto tag = fields.Child("Tag", *component);
        if (!tag.Fields({"name"}) || !tag.Text("name", entity.tag.emplace().name)) return false;
    }
    if (const auto* component = fields.Find("Camera")) {
        if (!ReadCamera(fields.Child("Camera", *component), entity.camera.emplace())) return false;
    }
    if (const auto* component = fields.Find("FreeFlyCameraController")) {
        if (!ReadController(fields.Child("FreeFlyCameraController", *component), entity.controller.emplace())) return false;
    }
    if (const auto* component = fields.Find("MeshRenderer")) {
        if (!ReadMeshRenderer(fields.Child("MeshRenderer", *component), entity.meshRenderer.emplace())) return false;
    }
    if (const auto* component = fields.Find("Hierarchy")) {
        if (!fields.Child("Hierarchy", *component).Fields({})) return false;
        entity.hierarchy = true;
    }
    if (!entity.transform && (entity.camera || entity.controller || entity.meshRenderer)) {
        return fields.Fail("Transform", "required by Camera, FreeFlyCameraController or MeshRenderer");
    }
    if (entity.controller && !entity.camera) return fields.Fail("Camera", "required by FreeFlyCameraController");
    return true;
}

bool ValidateGraph(SceneDocument& document, SceneDiagnostic& error) {
    // Each chain is walked once, even when every entity has a parent.
    enum class Visit { Visiting, Done };
    std::map<std::string_view, Visit> visits;
    for (auto& [id, description] : document.entities) {
        std::vector<std::string_view> chain;
        auto* current = &description;
        while (current) {
            const auto [visit, inserted] = visits.emplace(current->id, Visit::Visiting);
            if (!inserted) {
                if (visit->second == Visit::Done) break;
                error = {SceneStage::Schema, current->id, "parent", "parent links form a cycle"};
                return false;
            }

            chain.push_back(current->id);
            if (!current->parentId) break;
            const auto parent = document.entities.find(*current->parentId);
            if (parent == document.entities.end() || parent->second.id == current->id) {
                error = {SceneStage::Schema, current->id, "parent",
                    parent == document.entities.end() ? "parent id does not exist" : "entity cannot parent itself"};
                return false;
            }
            // SetParent installs Hierarchy on both endpoints in the initial load.
            current->hierarchy = true;
            parent->second.hierarchy = true;
            current = &parent->second;
        }
        for (const auto visited : chain) visits.find(visited)->second = Visit::Done;
    }
    return true;
}

ParseSceneResult ReadDocument(const Json& root) {
    SceneDiagnostic error{};
    Reader reader{root, error, "$"};
    if (!reader.Fields({"version", "sceneSettings", "entities"})) return error;
    const auto* version = reader.Find("version");
    if (!version || !version->is_number_integer() || *version != 2) {
        return SceneDiagnostic{SceneStage::Schema, {}, "$.version", "hot reload requires version 2"};
    }

    auto document = std::make_shared<SceneDocument>();
    const auto* settings = reader.Find("sceneSettings");
    if (!settings) return SceneDiagnostic{SceneStage::Schema, {}, "$.sceneSettings", "scene settings are required"};
    const auto settingsReader = reader.Child("sceneSettings", *settings);
    if (!settingsReader.Fields({"background", "activeCamera"}) ||
        !settingsReader.Vector("background", document->background) ||
        !settingsReader.Text("activeCamera", document->activeCameraId, true)) return error;

    const auto* entities = reader.Find("entities");
    if (!entities || !entities->is_array()) {
        return SceneDiagnostic{SceneStage::Schema, {}, "$.entities", "expected an entities array"};
    }

    for (std::size_t i = 0; i < entities->size(); ++i) {
        const auto path = "entities[" + std::to_string(i) + "]";
        EntityDescription entity;
        if (!ReadEntity(reader.Child(path, (*entities)[i]), entity)) return error;
        const auto id = entity.id;
        if (!document->entities.emplace(id, std::move(entity)).second) {
            return SceneDiagnostic{SceneStage::Schema, id, reader.Path(path) + ".id", "duplicate entity id"};
        }
    }
    if (!ValidateGraph(*document, error)) return error;

    const auto camera = document->entities.find(document->activeCameraId);
    if (camera == document->entities.end() || !camera->second.camera || !camera->second.transform) {
        return SceneDiagnostic{SceneStage::Schema, document->activeCameraId, "$.sceneSettings.activeCamera",
            "expected an existing entity with Camera and Transform"};
    }
    return SceneDocumentPtr(std::move(document));
}
} // namespace

ParseSceneResult ParseSceneDocument(std::string_view bytes) {
    try {
        return ReadDocument(Json::parse(bytes.begin(), bytes.end()));
    } catch (const Json::exception& error) {
        return SceneDiagnostic{SceneStage::Json, {}, "$", error.what()};
    }
}

} // namespace SceneReload
