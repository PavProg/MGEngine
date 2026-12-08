#include "SceneReloadService.hpp"

#include "core/JobSystem.hpp"
#include "core/profiler.hpp"
#include "logger/logger.hpp"

#include <cassert>
#include <exception>
#include <fstream>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>

namespace SceneReload {
namespace {

using Path = std::filesystem::path;
using Outcome = std::variant<ScenePatch, SceneDiagnostic>;

struct FileMetadata {
    std::filesystem::file_time_type modified;
    std::uintmax_t size;

    bool operator==(const FileMetadata& other) const {
        return modified == other.modified && size == other.size;
    }
};

struct FileBytes {
    FileMetadata metadata;
    std::string bytes;
};

struct Observation {
    std::shared_ptr<const std::string> bytes;
    std::optional<SceneFileFingerprint> fingerprint;
    std::optional<SceneDiagnostic> error;
};

bool SameError(const SceneDiagnostic& a, const SceneDiagnostic& b) {
    return std::tie(a.stage, a.entityId, a.field, a.message) == std::tie(b.stage, b.entityId, b.field, b.message);
}

bool SameObservation(const Observation& a, const Observation& b) {
    if (a.bytes && b.bytes) return a.bytes == b.bytes || *a.bytes == *b.bytes;
    return a.error && b.error && SameError(*a.error, *b.error);
}

std::optional<FileMetadata> GetMetadata(const Path& path, std::error_code& error) {
    if (!std::filesystem::is_regular_file(path, error)) return std::nullopt;
    const auto modified = std::filesystem::last_write_time(path, error);
    if (error) return std::nullopt;
    const auto size = std::filesystem::file_size(path, error);
    if (error) return std::nullopt;
    return FileMetadata{modified, size};
}

SceneDiagnostic ReadError(std::string message) {
    return {SceneStage::Read, {}, "$", std::move(message)};
}

std::variant<FileBytes, SceneDiagnostic> ReadFile(const Path& path) {
    std::error_code error;
    const auto before = GetMetadata(path, error);
    if (!before) return ReadError(error ? error.message() : "scene is not a regular file");

    std::ifstream stream(path, std::ios::binary);
    if (!stream) return ReadError("cannot open the scene");
    std::string bytes;
    char buffer[8192];
    while (stream.read(buffer, sizeof(buffer))) bytes.append(buffer, sizeof(buffer));
    bytes.append(buffer, static_cast<std::size_t>(stream.gcount()));
    if (stream.bad() || !stream.eof()) return ReadError("cannot read the scene");

    const auto after = GetMetadata(path, error);
    if (!after || !(*before == *after) || bytes.size() != before->size) {
        return ReadError("scene changed while reading");
    }
    return FileBytes{*before, std::move(bytes)};
}

Observation ReadSnapshot(const Path& path) {
    auto first = ReadFile(path);
    if (auto* error = std::get_if<SceneDiagnostic>(&first)) return {{}, {}, std::move(*error)};
    auto second = ReadFile(path);
    if (auto* error = std::get_if<SceneDiagnostic>(&second)) return {{}, {}, std::move(*error)};

    // A save may preserve both mtime and size. Accept only two identical full reads.
    const auto& a = std::get<FileBytes>(first);
    auto& b = std::get<FileBytes>(second);
    if (!(a.metadata == b.metadata) || a.bytes != b.bytes) return {{}, {}, ReadError("scene changed while reading")};

    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char byte : b.bytes) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    const SceneFileFingerprint fingerprint{b.bytes.size(), hash};
    return {std::make_shared<const std::string>(std::move(b.bytes)), fingerprint, {}};
}

struct WorkInput {
    Path path;
    SceneDocumentPtr appliedDocument;
    std::uint64_t baseRevision;
    std::uint64_t generation;
    std::optional<Observation> previous;
    bool skipUnchanged;
};

struct WorkResult {
    std::uint64_t baseRevision;
    SceneDocumentPtr base;
    std::optional<Observation> observed;
    std::optional<Outcome> outcome;
    bool superseded = false;
};

WorkResult Scan(const WorkInput& input) {
    MGE_PROFILE_SCOPE_N("SceneReadParse");
    auto observed = ReadSnapshot(input.path);
    const bool unchanged = input.previous && SameObservation(*input.previous, observed);
    WorkResult result{input.baseRevision, input.appliedDocument, {}, {}};

    if (input.skipUnchanged && unchanged) {
        result.observed = std::move(observed);
        return result;
    }
    if (observed.error) {
        result.outcome = *observed.error;
        result.observed = std::move(observed);
        return result;
    }

    auto parsed = ParseSceneDocument(*observed.bytes);
    if (auto* document = std::get_if<SceneDocumentPtr>(&parsed)) {
        const auto generation = input.generation + (unchanged ? 0 : 1);
        result.outcome = BuildScenePatch(*input.appliedDocument, std::move(*document), generation, input.baseRevision);
    } else {
        result.outcome = std::get<SceneDiagnostic>(std::move(parsed));
    }

    // Validation/diff may take longer than a save. Publish the new observation, but
    // defer preparation to the next scan if it no longer matches the parsed bytes.
    auto verified = ReadSnapshot(input.path);
    if (!SameObservation(observed, verified)) {
        result.outcome.reset();
        result.superseded = true;
        if (verified.error) result.outcome = *verified.error;
    }
    result.observed = std::move(verified);
    return result;
}

// A single-result mailbox is sufficient because the main thread permits one outstanding job.
struct Mailbox {
    std::mutex mutex;
    std::optional<WorkResult> result;

    void Publish(WorkResult completed) {
        std::lock_guard<std::mutex> lock(mutex);
        result = std::move(completed);
    }

    std::optional<WorkResult> Take() {
        std::lock_guard<std::mutex> lock(mutex);
        return std::exchange(result, std::nullopt);
    }
};

Outcome Cancelled() {
    return SceneDiagnostic{SceneStage::Cancelled, {}, "$", "scene scan cancelled"};
}

const char* StageName(SceneStage stage) {
    switch (stage) {
        case SceneStage::Read: return "read";
        case SceneStage::Json: return "JSON";
        case SceneStage::Schema: return "schema";
        case SceneStage::Cancelled: return "cancelled";
        case SceneStage::Internal: return "internal";
    }
    return "unknown";
}

} // namespace

struct SceneReloadService::State {
    State(JobSystem& jobSystem, std::filesystem::path filePath) : jobs(jobSystem), path(std::move(filePath)) {
        std::error_code error;
        auto absolute = std::filesystem::absolute(path, error);
        if (!error) path = std::move(absolute);
    }

    JobSystem& jobs;
    std::filesystem::path path;
    std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();
    const std::thread::id mainThread = std::this_thread::get_id();

    Clock::time_point nextScan = Clock::time_point::min();
    std::optional<Observation> observation;
    std::uint64_t generation = 0;
    std::optional<std::uint64_t> checkedRevision;
    SceneDocumentPtr checkedBase;
    SceneDocumentPtr publishedTarget;
    bool pending = false;
    bool stopped = false;
    bool retryRequested = false;

    std::optional<SceneDiagnostic> lastLoggedError;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> lastLoggedVersion;

    std::string LogPrefix(std::uint64_t observedGeneration, std::uint64_t baseRevision) const {
        return "Scene reload " + path.u8string() + " [generation " + std::to_string(observedGeneration) +
            ", base revision " + std::to_string(baseRevision) + "] ";
    }

    void Log(const SceneReloadResult& result) {
        const auto key = std::make_pair(result.generation, result.baseRevision);
        const auto* error = std::get_if<SceneDiagnostic>(&result.outcome);
        const bool sameError = error && lastLoggedError && SameError(*error, *lastLoggedError);
        if (lastLoggedVersion == key && (sameError || (!error && !lastLoggedError))) return;

        const auto prefix = LogPrefix(result.generation, result.baseRevision);
        if (error) {
            const auto message = prefix + StageName(error->stage) + " " + error->entityId + " " +
                error->field + ": " + error->message;
            if (error->stage == SceneStage::Cancelled) Logger::Info(message);
            else Logger::Warning(message);
        } else {
            const auto& patch = std::get<ScenePatch>(result.outcome);
            const auto count = patch.entities.size() + patch.components.size() + patch.parents.size() +
                patch.settings.Has(SettingsField::Background) + patch.settings.Has(SettingsField::ActiveCamera);
            Logger::Info(prefix + "prepared " + std::to_string(count) + " operations");
        }

        lastLoggedVersion = key;
        if (error) lastLoggedError = *error;
        else lastLoggedError.reset();
    }

    void Submit(WorkInput input) {
        // All captures survive independently of State. Shutdown can discard or drain the mailbox.
        auto completion = mailbox;
        const auto revision = input.baseRevision;
        auto base = input.appliedDocument;
        pending = true;
        try {
            jobs.Submit([completion, input = std::move(input)] {
                try {
                    completion->Publish(Scan(input));
                } catch (const std::exception& error) {
                    completion->Publish({input.baseRevision, input.appliedDocument, {},
                        SceneDiagnostic{SceneStage::Internal, {}, "$", error.what()}});
                } catch (...) {
                    completion->Publish({input.baseRevision, input.appliedDocument, {},
                        SceneDiagnostic{SceneStage::Internal, {}, "$", "unexpected scene scan failure"}});
                }
            }, JobPriority::Low, [completion, revision, base] {
                completion->Publish({revision, base, {}, Cancelled()});
            });
        } catch (const std::exception& error) {
            completion->Publish({revision, std::move(base), {},
                SceneDiagnostic{SceneStage::Internal, {}, "$", error.what()}});
        }
    }
};

SceneReloadService::SceneReloadService(JobSystem& jobs, std::filesystem::path path)
    : m_state(std::make_unique<State>(jobs, std::move(path))) {}

SceneReloadService::~SceneReloadService() = default;

std::optional<SceneReloadResult> SceneReloadService::Tick(Clock::time_point now, SceneDocumentPtr appliedDocument,
    std::uint64_t appliedRevision) {
    MGE_PROFILE_SCOPE_N("SceneReloadScan");
    auto& state = *m_state;
    assert(std::this_thread::get_id() == state.mainThread);
    std::optional<SceneReloadResult> result;
    if (auto completed = state.mailbox->Take()) {
        state.pending = false;
        const auto fingerprint = completed->observed ? completed->observed->fingerprint : std::nullopt;
        const bool changed = completed->observed &&
            (completed->superseded || !state.observation || !SameObservation(*state.observation, *completed->observed));
        if (changed) {
            ++state.generation;
            state.observation = std::move(completed->observed);
            state.checkedRevision.reset();
            state.checkedBase.reset();
            state.publishedTarget.reset();
        }
        if (state.stopped) {
            result = SceneReloadResult{state.generation, completed->baseRevision, {}, Cancelled()};
        } else if (completed->baseRevision != appliedRevision || completed->base != appliedDocument) {
            Logger::Info(state.LogPrefix(state.generation, completed->baseRevision) +
                "discarded stale base, applied revision " + std::to_string(appliedRevision));
            state.nextScan = now;
        } else if (completed->outcome) {
            state.checkedRevision = appliedRevision;
            state.checkedBase = appliedDocument;
            auto& outcome = *completed->outcome;
            if (auto* patch = std::get_if<ScenePatch>(&outcome)) {
                assert(patch->generation == state.generation);
                state.publishedTarget = patch->target;
            } else {
                state.publishedTarget.reset();
                if (!completed->observed) {
                    state.checkedRevision.reset();
                    state.checkedBase.reset();
                }
            }
            result = SceneReloadResult{state.generation, appliedRevision, fingerprint, std::move(outcome)};
        } else if (completed->superseded) {
            Logger::Info(state.LogPrefix(state.generation, completed->baseRevision) +
                "discarded preparation because the scene changed");
        } else if (!changed && state.publishedTarget && now >= state.nextScan) {
            // A slow unchanged verification should leave a commit window before another poll.
            state.nextScan = now + ScanInterval;
        }

        if (result) state.Log(*result);
    }

    if (!state.stopped && !state.jobs.IsShuttingDown() && !state.pending && appliedDocument &&
        now >= state.nextScan) {
        const bool sameBase = state.checkedRevision == appliedRevision && state.checkedBase == appliedDocument;
        const bool alreadyApplied = state.publishedTarget == appliedDocument;
        const bool skip = !state.retryRequested && (sameBase || alreadyApplied);
        state.retryRequested = false;
        state.nextScan = now + ScanInterval;
        state.Submit({state.path, std::move(appliedDocument), appliedRevision, state.generation, state.observation, skip});
    }
    return result;
}

std::uint64_t SceneReloadService::LatestGeneration() const { return m_state->generation; }
bool SceneReloadService::HasPendingScan() const { return m_state->pending; }
const std::filesystem::path& SceneReloadService::Path() const { return m_state->path; }

bool SceneReloadService::CanCommit(const ScenePatch& patch, std::uint64_t appliedRevision, Clock::time_point now) const {
    const auto& state = *m_state;
    assert(std::this_thread::get_id() == state.mainThread);
    return !state.stopped && !state.jobs.IsShuttingDown() && !state.pending && !state.retryRequested &&
        now < state.nextScan && patch.generation == state.generation &&
        patch.baseRevision == appliedRevision && patch.target && patch.target == state.publishedTarget;
}

void SceneReloadService::RetryCurrent() {
    assert(std::this_thread::get_id() == m_state->mainThread);
    if (!m_state->stopped) m_state->retryRequested = true;
}

void SceneReloadService::StopRequests() {
    assert(std::this_thread::get_id() == m_state->mainThread);
    m_state->stopped = true;
}

} // namespace SceneReload
