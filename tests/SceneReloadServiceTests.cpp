#include "scene/SceneReloadService.hpp"

#include "core/JobSystem.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace SceneReload;
using namespace std::chrono_literals;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string Scene(char texture) {
    return std::string(R"({"version":2,"sceneSettings":{"activeCamera":"cam"},"entities":[
        {"id":"cam","components":{"Transform":{},"Camera":{}}},
        {"id":"cube","components":{"Transform":{},"MeshRenderer":{"mesh":"a.obj","shader":"shader","texture":")") +
        texture + R"(.png"}}}]})";
}

void Write(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    file.close();
    Check(static_cast<bool>(file), "could not write fixture file");
}

struct Fixture {
    std::filesystem::path directory = std::filesystem::temp_directory_path() /
        ("mge-scene-reload-" + std::to_string(SceneReloadService::Clock::now().time_since_epoch().count()));
    std::filesystem::path file = directory / "scene.json";

    Fixture() { Check(std::filesystem::create_directory(directory), "could not create fixture folder"); }
    ~Fixture() {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }
};

struct Scenario {
    Fixture fixture;
    JobSystem jobs;
    SceneReloadService service{jobs, fixture.file};
    SceneDocumentPtr applied = std::get<SceneDocumentPtr>(ParseSceneDocument(Scene('a')));
    std::uint64_t revision = 1;
    SceneReloadService::Clock::time_point now{};

    Scenario() { jobs.Init(0); }

    std::optional<SceneReloadResult> Tick() { return service.Tick(now, applied, revision); }

    std::optional<SceneReloadResult> Finish() {
        jobs.WaitIdle();
        return Tick();
    }

    std::optional<SceneReloadResult> NextScan() {
        now += SceneReloadService::ScanInterval;
        Check(!Tick() && service.HasPendingScan(), "scan was not queued");
        return Finish();
    }
};

ScenePatch Patch(std::optional<SceneReloadResult> result) {
    Check(result.has_value() && result->fingerprint.has_value(), "expected a result with a file fingerprint");
    auto* patch = std::get_if<ScenePatch>(&result->outcome);
    Check(patch != nullptr && patch->generation == result->generation, "expected a patch");
    return std::move(*patch);
}

void Error(const std::optional<SceneReloadResult>& result, SceneStage expected) {
    const auto* diagnostic = result ? std::get_if<SceneDiagnostic>(&result->outcome) : nullptr;
    Check(diagnostic && diagnostic->stage == expected, "expected a diagnostic for the indicated stage");
}

void CheckFileChanges() {
    Scenario run;
    Write(run.fixture.file, Scene('a'));
    const auto originalTime = std::filesystem::last_write_time(run.fixture.file);

    Check(!run.Tick() && run.service.HasPendingScan(), "initial scan is missing");
    auto initial = run.Finish();
    const auto firstFingerprint = initial ? initial->fingerprint : std::nullopt;
    Check(Patch(std::move(initial)).Empty(), "unchanged initial file generated operations");

    Write(run.fixture.file, Scene('b'));
    std::filesystem::last_write_time(run.fixture.file, originalTime);
    auto modified = run.NextScan();
    Check(firstFingerprint && modified && modified->fingerprint &&
        modified->fingerprint->size == firstFingerprint->size && modified->fingerprint->hash != firstFingerprint->hash,
        "change with unchanged mtime and size was missed");
    const auto b = Patch(std::move(modified));
    Check(b.components.size() == 1 && run.service.CanCommit(b, run.revision, run.now), "valid patch is not ready");

    // Simulate acceptance in the applier. Unchanged polls must not generate another patch or revision.
    run.applied = b.target;
    ++run.revision;
    Check(!run.NextScan(), "accepted bytes were reissued");
    Check(!run.service.CanCommit(b, run.revision, run.now), "previous revision was still accepted");

    const auto pendingSave = run.fixture.directory / "replacement.json";
    const auto original = run.fixture.directory / "previous.json";
    Write(pendingSave, Scene('c'));
    std::filesystem::rename(run.fixture.file, original);
    const auto unavailable = run.NextScan();
    Error(unavailable, SceneStage::Read);
    Check(!unavailable->fingerprint, "missing file has a fingerprint");
    Check(!run.NextScan(), "same file error was repeated");

    std::filesystem::rename(pendingSave, run.fixture.file);
    const auto c = Patch(run.NextScan());
    Check(c.target->entities.at("cube").meshRenderer->texture == "c.png", "rename replacement was missed");
    Check(run.service.CanCommit(c, run.revision, run.now), "recovered patch is not current");

    // Resource loading can fail outside this service. Re-run the same bytes on request.
    run.service.RetryCurrent();
    Check(!run.service.CanCommit(c, run.revision, run.now), "failed candidate was kept eligible");
    const auto retry = Patch(run.NextScan());
    Check(retry.generation == c.generation && retry.target != c.target &&
        run.service.CanCommit(retry, run.revision, run.now), "unchanged scene could not be retried");
}

void CheckFreshness() {
    Scenario run;
    Write(run.fixture.file, Scene('b'));
    run.Tick();
    run.jobs.WaitIdle(); // Leave A's result in the mailbox while further saves happen.
    Write(run.fixture.file, Scene('c'));
    run.now += SceneReloadService::ScanInterval;
    const auto a = Patch(run.Tick());
    Check(!run.service.CanCommit(a, run.revision, run.now), "older prepared patch could commit during a pending scan");
    Check(run.jobs.GetJobsInFlight() == 1, "more than one pending job");
    Write(run.fixture.file, "{"); // Save C before the queued scan starts reading.
    Error(run.Finish(), SceneStage::Json);
    Check(run.service.LatestGeneration() > a.generation &&
        !run.service.CanCommit(a, run.revision, run.now), "new invalid JSON did not supersede the patch");

    Write(run.fixture.file, Scene('d'));
    run.now += SceneReloadService::ScanInterval;
    run.Tick();
    run.jobs.WaitIdle();
    run.applied = std::get<SceneDocumentPtr>(ParseSceneDocument(Scene('c')));
    ++run.revision;
    Check(!run.Tick() && run.service.HasPendingScan(), "old base revision was published or not rescheduled");
    const auto d = Patch(run.Finish());
    Check(d.baseRevision == run.revision && d.components.size() == 1 &&
        d.target->entities.at("cube").meshRenderer->texture == "d.png", "wrong revision after rescheduling");
}

void CheckStop() {
    Scenario run;
    Write(run.fixture.file, Scene('b'));
    run.Tick();
    run.service.StopRequests();
    run.jobs.Shutdown();
    Error(run.Tick(), SceneStage::Cancelled);
    run.now += 2s;
    Check(!run.Tick() && !run.service.HasPendingScan(), "stop did not drain and terminate requests");

    // A queued job can outlive the service; the mailbox and inputs are retained by the job.
    JobSystem jobs;
    jobs.Init(0);
    {
        SceneReloadService service(jobs, run.fixture.file);
        service.Tick(run.now, run.applied, run.revision);
    }
    jobs.WaitIdle();
}
} // namespace

int main() {
    try {
        CheckFileChanges();
        CheckFreshness();
        CheckStop();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
