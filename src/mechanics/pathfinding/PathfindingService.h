#pragma once

#include "FlowField.h"
#include "GridAStar.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace pathfinding {

/// One search, handed to the workers; everything it reads is in here
class PathJob
{
public:
    SearchRules rules;
    SearchRequest request;

    /// Nobody wants the result any more, skip it if it hasn't started
    std::atomic<bool> cancelled { false };

    /// Only builds what searches with these rules need (see prepare())
    bool prepareOnly = false;

    /// A flow field instead of a path (see requestField())
    bool flowField = false;
    FlowFieldRequest fieldRequest;

private:
    friend class PathfindingService;

    // Guarded by the mutex of the service
    bool started = false;
    bool done = false;
    SearchResult result;
    std::shared_ptr<const FlowField> field;
};
using PathTicket = std::shared_ptr<PathJob>;

/// Searches for paths on a few threads, so the game doesn't stop for them.
/// The results are the same whichever thread runs a search, and the caller
/// decides when to take one (a fixed number of updates later), so the game
/// plays out the same however fast the computer is.
class PathfindingService
{
public:
    static PathfindingService &Inst();

    ~PathfindingService();

    PathTicket request(SearchRules rules, SearchRequest request) noexcept;

    /// The result, waiting for it if it isn't done yet (or running it here
    /// if no worker has started it)
    SearchResult take(const PathTicket &ticket) noexcept;

    void cancel(const PathTicket &ticket) noexcept;

    /// A flow field for a group; the ticket is shared by the group, so it
    /// isn't cancelled when one of them gives up
    PathTicket requestField(SearchRules rules, FlowFieldRequest request) noexcept;

    /// The field, waiting for it like take(); every unit of the group can
    /// take it
    std::shared_ptr<const FlowField> takeField(const PathTicket &ticket) noexcept;

    /// Builds in the background what long searches with these rules are
    /// going to need, so the first one doesn't have to wait for it; nothing
    /// without workers
    PathTicket prepare(SearchRules rules) noexcept;

    /// Until the job is done (doing it here if nobody started it yet)
    void wait(const PathTicket &ticket) noexcept { if (ticket) { finish(ticket); } }

    /// 0 runs every search on the calling thread, right away
    void setWorkerCount(const int count) noexcept;
    int workerCount() const noexcept { return int(m_workers.size()); }

private:
    PathfindingService();

    void queue(const PathTicket &ticket) noexcept;
    /// Until the ticket is done, running it here if nobody started it
    void finish(const PathTicket &ticket) noexcept;
    void work() noexcept;
    void run(PathJob &job) noexcept;
    void stopWorkers() noexcept;

    std::mutex m_mutex;
    std::condition_variable m_wakeWorkers;
    std::condition_variable m_jobDone;
    std::deque<PathTicket> m_queue;
    std::vector<std::thread> m_workers;
    bool m_stopping = false;
};

} // namespace pathfinding
