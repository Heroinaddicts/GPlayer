#include "JoinResources.h"
#include "../PlayerPackage.h"
#include <Foundation/StandaloneTask.h>
#include <algorithm>
#include <atomic>
#include <utility>

namespace GPlayer {
namespace {
struct ReadBatch {
    PreparedResources::ReadPlan Plan;
    PreparedResources::ResidentResources Result;
    std::string Error;
};

// Worker captures never borrow the loader, Runtime, or mutable Package.
// Once a task has completed, only owner-thread callbacks change its status.
struct ReadJob {
    std::vector<GRuntime::ResourceReference> Roots;
    std::vector<ReadBatch> Batches;
    std::string Error;
    std::atomic<std::uint64_t> Bytes{0};
    bool Finished = false;
    bool Succeeded = false;
    bool Reading = false;

    bool Plan(Package::ReadSession& session, Foundation::ITaskContext& task) {
        PreparedResources::ReadPlan plan;
        if (!session.PrepareReadPlan(Roots, plan, [&] { return task.IsCancellationRequested(); }, Error))
            return false;
        // Bound submission and completion work independently of asset count.
        Batches.resize(std::min<std::size_t>(plan.Entries.size(), 8));
        std::size_t index = 0;
        for (auto& entry : plan.Entries)
            Batches[index++ % Batches.size()].Plan.Entries.push_back(std::move(entry));
        return true;
    }

    bool Read(std::size_t index, Foundation::ITaskContext& task) {
        auto& batch = Batches[index];
        return PreparedResources::ReadPrepared(batch.Plan, batch.Result,
            [&] { return task.IsCancellationRequested(); },
            [&](std::uint64_t count) { Bytes.fetch_add(count, std::memory_order_relaxed); },
            batch.Error);
    }
};
}

struct JoinResources::Impl {
    Package& Assets;
    GRuntime::IGRuntime& Runtime;
    GRuntime::RuntimeProjectSettings Settings;
    std::shared_ptr<Package::ReadSession> Session;
    std::shared_ptr<ReadJob> Job;
    Foundation::StandaloneTask Tasks;
    std::uint64_t Owner = Foundation::InvalidTaskOwnerId;
    std::uint64_t Completed = 0;
    bool Configured = false;

    Impl(Package& assets, GRuntime::IGRuntime& runtime, GRuntime::RuntimeProjectSettings settings)
        : Assets(assets), Runtime(runtime), Settings(std::move(settings)), Session(assets.BeginJoin()) {}

    bool StartPlan() {
        if (Owner == Foundation::InvalidTaskOwnerId) {
            if (!Tasks.Start()) return false;
            Owner = Tasks.Api()->RegisterTaskOwner();
            if (Owner == Foundation::InvalidTaskOwnerId) return false;
        }
        const auto result = Tasks.Api()->SubmitTask({Owner},
            [job = Job, session = Session](auto& code, Foundation::ITaskContext& task) {
                const bool ok = job->Plan(*session, task);
                code = ok ? 0 : -1;
                return ok;
            },
            [job = Job](const auto&, bool ok, const auto&) {
                job->Succeeded = ok;
                job->Finished = true;
            });
        return result.Accepted();
    }

    bool StartReads() {
        auto* group = Tasks.Api()->CreateTaskGroup();
        if (!group) return false;
        Job->Finished = Job->Succeeded = false;
        Job->Reading = true;
        for (std::size_t index = 0; index < Job->Batches.size(); ++index) {
            if (!group->AddTask([job = Job, index](auto& code, Foundation::ITaskContext& task) {
                const bool ok = job->Read(index, task);
                code = ok ? 0 : -1;
                return ok;
            }, [](const auto&, bool, const auto&) {})) return false;
        }
        return group->SetTasksAllCompletedCallback([job = Job](bool ok, int, int) {
            job->Succeeded = ok;
            job->Finished = true;
        }) && group->Start({Owner}).Accepted();
    }
};

JoinResources::JoinResources(Package& package, GRuntime::IGRuntime& runtime, GRuntime::RuntimeProjectSettings settings)
    : _Impl(std::make_unique<Impl>(package, runtime, std::move(settings))) {}

JoinResources::~JoinResources() { Cancel(); }

bool JoinResources::Begin(std::span<const GRuntime::ResourceReference> roots, std::string& error) {
    auto& state = *_Impl;
    error.clear();
    if (!state.Session || state.Job) {
        error = "Local resource load already active or cancelled";
        return false;
    }
    state.Job = std::make_shared<ReadJob>();
    for (const auto& root : roots)
        if (!state.Session->Contains(root)) state.Job->Roots.push_back(root);
    if (state.Job->Roots.empty()) {
        state.Job->Succeeded = state.Job->Finished = true;
        return true;
    }
    if (state.StartPlan()) return true;
    error = "Cannot submit local resource plan";
    Cancel();
    return false;
}

bool JoinResources::Poll(bool& done, std::string& error) {
    auto& state = *_Impl;
    error.clear();
    done = false;
    if (!state.Job) {
        error = "No active local resource load";
        return false;
    }
    if (state.Tasks.Api()) state.Tasks.Update();
    auto& job = *state.Job;
    if (!job.Finished) return true;
    if (!job.Succeeded) {
        error = job.Error;
        for (const auto& batch : job.Batches)
            if (!batch.Error.empty()) { error = batch.Error; break; }
        if (error.empty()) error = "Local resource loading failed";
        Cancel();
        return false;
    }
    if (!job.Reading && !job.Batches.empty()) {
        if (state.StartReads()) return true;
        error = "Cannot submit local resource reads";
        Cancel();
        return false;
    }
    PreparedResources::ResidentResources ready;
    for (auto& batch : job.Batches) ready.merge(batch.Result);
    if (!state.Assets.InstallResidentResources(*state.Session, std::move(ready), error) ||
        (!state.Configured && !Package::ApplyProjectSettings(state.Runtime, state.Settings, error))) {
        Cancel();
        return false;
    }
    state.Configured = true;
    state.Completed = Progress() + 1;
    state.Job.reset();
    done = true;
    return true;
}

std::uint64_t JoinResources::Progress() const noexcept {
    const auto& state = *_Impl;
    return state.Completed + (state.Job ? state.Job->Bytes.load(std::memory_order_relaxed) : 0);
}

void JoinResources::Cancel() noexcept {
    auto& state = *_Impl;
    if (!state.Session) return;
    if (state.Owner != Foundation::InvalidTaskOwnerId)
        state.Tasks.Api()->UnregisterTaskOwner(state.Owner);
    state.Assets.CancelJoin(*state.Session);
    state.Session.reset();
    state.Job.reset();
}
}
