#include "scene/ScenePatch.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace {
using namespace SceneReload;
using nlohmann::json;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

SceneDocumentPtr Parse(const json& source) {
    auto result = ParseSceneDocument(source.dump());
    if (auto* error = std::get_if<SceneDiagnostic>(&result)) {
        throw std::runtime_error(error->field + ": " + error->message);
    }
    return std::get<SceneDocumentPtr>(std::move(result));
}

void CheckError(const json& source, const char* field, const char* id = "") {
    auto result = ParseSceneDocument(source.dump());
    const auto* error = std::get_if<SceneDiagnostic>(&result);
    Check(error && error->stage == SceneStage::Schema && error->entityId == id &&
        error->field.find(field) != std::string::npos, field);
}

void CheckDocument(const json& source) {
    const auto base = Parse(source);
    Check(base->activeCameraId == "MainCamera" && base->entities.count("DemoCube") == 1, "unexpected demo scene");

    auto modified = source;
    std::reverse(modified["entities"].begin(), modified["entities"].end());
    for (auto& entity : modified["entities"]) {
        if (entity["id"] == "DemoCube") entity["components"]["MeshRenderer"]["tint"] = {1, 1, 1, 1};
        if (entity["id"] == "Floor") entity["components"]["Transform"]["rotation"] = {-2, 0, 0, 0};
    }
    Check(BuildScenePatch(*base, Parse(modified), 1, 9).Empty(), "order or explicit defaults produced a patch");

    modified = source;
    auto& renderer = modified["entities"][1]["components"]["MeshRenderer"];
    renderer["texture"] = "assets/textures/test.png";
    auto changingTexture = BuildScenePatch(*base, Parse(modified), 2, 9);
    Check(changingTexture.generation == 2 && changingTexture.baseRevision == 9 &&
        IsMeshRendererOnlyPatch(changingTexture) && changingTexture.components.size() == 1, "wrong texture patch");
    const auto& update = changingTexture.components.front();
    PropertyMask textureOnly;
    textureOnly.Add(MeshRendererField::Texture);
    Check(update.id == "DemoCube" && update.changed.bits == textureOnly.bits, "texture patch changed unrelated values");

    modified = source;
    modified["entities"][1]["components"]["Transform"].erase("scale");
    modified["entities"][2]["components"]["Tag"] = {{"name", "ground"}};
    modified["sceneSettings"]["background"] = {0, 0, 0, 1};
    auto properties = BuildScenePatch(*base, Parse(modified), 3, 9);
    Check(!IsMeshRendererOnlyPatch(properties) && properties.components.size() == 2 &&
        properties.components[0].changed.Has(TransformField::Scale) &&
        !properties.components[0].changed.Has(TransformField::Position) &&
        properties.components[1].action == ComponentAction::Add &&
        properties.settings.Has(SettingsField::Background), "wrong property or setting operation");
    Check(properties.target->entities.at("DemoCube").transform->scale == glm::vec3(1.0f), "scale default missing");

    modified = source;
    modified["entities"][1]["id"] = "Renamed";
    modified["entities"][2]["parent"] = "Renamed";
    auto structural = BuildScenePatch(*base, Parse(modified), 4, 9);
    Check(structural.entities.size() == 2 && structural.entities[0].id == "DemoCube" &&
        structural.entities[0].action == EntityAction::Remove && structural.entities[1].id == "Renamed" &&
        structural.entities[1].action == EntityAction::Create, "renamed entity did not generate remove/create");
    Check(structural.parents.size() == 1 && structural.parents[0].parentId == "Renamed" &&
        structural.target->entities.at("Renamed").hierarchy, "parent edge not represented");
    const auto reversed = BuildScenePatch(*structural.target, base, 5, 10);
    Check(reversed.parents.size() == 1 && !reversed.parents[0].parentId &&
        reversed.components.size() == 1 && reversed.components[0].component == ComponentKind::Hierarchy &&
        reversed.components[0].action == ComponentAction::Remove, "parent or derived component removal was lost");
}

void CheckInvalidDocuments(const json& source) {
    auto bad = source;
    bad["version"] = 1;
    CheckError(bad, "$.version");
    bad = source;
    bad["entities"][1]["components"]["MeshRenderer"]["texture"] = 7;
    CheckError(bad, ".texture", "DemoCube");
    bad = source;
    bad["entities"][1]["components"]["MeshRenderer"]["shader"] = "assets/shaders/model.VERT";
    CheckError(bad, ".shader", "DemoCube");
    bad = source;
    bad["entities"][1]["components"]["Transform"]["rotation"] = {0, 0, 0, 0};
    CheckError(bad, ".rotation", "DemoCube");
    bad = source;
    bad["entities"][1]["components"]["Transform"]["scale"] = {1, 1};
    CheckError(bad, ".scale", "DemoCube");
    bad = source;
    bad["entities"][1]["components"]["Transform"]["position"] = {1.0e80, 0, 0};
    CheckError(bad, ".position", "DemoCube");
    bad = source;
    bad["entities"][1]["components"]["WorldTransform"] = json::object();
    CheckError(bad, ".WorldTransform", "DemoCube");
    bad = source;
    bad["entities"][1]["components"]["Tag"] = {{"label", "bad field"}};
    CheckError(bad, ".Tag.label", "DemoCube");
    bad = source;
    bad["entities"][1]["id"] = "MainCamera";
    CheckError(bad, ".id", "MainCamera");
    bad = source;
    bad["entities"][1]["id"] = "";
    CheckError(bad, ".id");
    bad = source;
    bad["entities"][1]["parent"] = "Unknown";
    CheckError(bad, "parent", "DemoCube");
    bad["entities"][1]["parent"] = "DemoCube";
    CheckError(bad, "parent", "DemoCube");
    bad["entities"][1]["parent"] = "Floor";
    bad["entities"][2]["parent"] = "DemoCube";
    CheckError(bad, "parent", "DemoCube");
    bad = source;
    bad["entities"][0]["components"]["Camera"]["near"] = -1;
    CheckError(bad, ".near", "MainCamera");
    bad = source;
    bad["entities"][0]["components"]["FreeFlyCameraController"]["moveSpeed"] = -1;
    CheckError(bad, ".moveSpeed", "MainCamera");
    bad = source;
    bad["sceneSettings"]["activeCamera"] = "DemoCube";
    CheckError(bad, ".activeCamera", "DemoCube");

    const auto invalidJson = ParseSceneDocument("{");
    const auto* diagnostic = std::get_if<SceneDiagnostic>(&invalidJson);
    Check(diagnostic && diagnostic->stage == SceneStage::Json, "invalid JSON did not report syntax stage");
}
} // namespace

int main(int argc, char** argv) {
    try {
        std::ifstream file(argc > 1 ? argv[1] : "assets/scenes/camera_scene.json", std::ios::binary);
        Check(static_cast<bool>(file), "camera_scene.json is required");
        const auto source = json::parse(file);
        CheckDocument(source);
        CheckInvalidDocuments(source);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
