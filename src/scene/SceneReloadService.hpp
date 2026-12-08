#pragma once

#include "ScenePatch.hpp"

#include <chrono>
#include <filesystem>

class JobSystem;

namespace SceneReload {

struct SceneFileFingerprint {
    std::uintmax_t size;
    std::uint64_t hash;
};

struct SceneReloadResult {
    std::uint64_t generation;
    std::uint64_t baseRevision;
    std::optional<SceneFileFingerprint> fingerprint;
    std::variant<ScenePatch, SceneDiagnostic> outcome;
};

// Main-thread API. Jobs own their input document and a mailbox, and never access the live scene.
class SceneReloadService {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto ScanInterval = std::chrono::milliseconds(500);

    SceneReloadService(JobSystem& jobs, std::filesystem::path path);
    ~SceneReloadService();
    SceneReloadService(const SceneReloadService&) = delete;
    SceneReloadService& operator=(const SceneReloadService&) = delete;

    // Call every frame with SceneInstance's last committed document and revision,
    // even while a PreparedScenePatch is waiting for resources.
    std::optional<SceneReloadResult> Tick(Clock::time_point now, SceneDocumentPtr appliedDocument,
        std::uint64_t appliedRevision);

    std::uint64_t LatestGeneration() const;
    bool HasPendingScan() const;
    const std::filesystem::path& Path() const;

    // Hand a returned ScenePatch to Prepare/Poll on the main thread. After Tick,
    // call CanCommit immediately before any ECS mutation, using the same clock value.
    // After a successful commit, retain that exact target as the new appliedDocument.
    bool CanCommit(const ScenePatch& patch, std::uint64_t appliedRevision, Clock::time_point now) const;

    // After resource failure, let the same saved JSON be prepared again on the next scan.
    // The applier is still responsible for releasing failed resource handles before retrying.
    void RetryCurrent();
    void StopRequests();

private:
    struct State;
    std::unique_ptr<State> m_state;
};

} // namespace SceneReload
