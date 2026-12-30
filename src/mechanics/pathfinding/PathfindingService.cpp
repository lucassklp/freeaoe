#include "PathfindingService.h"

#include "HierarchicalGraph.h"

#include "core/Logger.h"
#include "global/Config.h"

#include <algorithm>
#include <string>

namespace pathfinding {

namespace {
// The arrays are big, so each thread keeps its own
thread_local GridAStar s_search;

constexpr int DefaultWorkers = 2;
}

PathfindingService &PathfindingService::Inst()
{
    // Never destroyed: actions can still cancel searches while the program
    // exits, after the static objects are gone
    static PathfindingService *instance = new PathfindingService;
    return *instance;
}

PathfindingService::PathfindingService()
{
    int count = DefaultWorkers;
    if (Config::Inst().isOptionSet(Config::PathThreads)) {
        try {
            count = std::clamp(std::stoi(Config::Inst().getValue(Config::PathThreads)), 0, 16);
        } catch (const std::exception &) {
            WARN << "Invalid number of pathfinding threads" << Config::Inst().getValue(Config::PathThreads);
        }
    }
    setWorkerCount(count);
}

PathfindingService::~PathfindingService()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const PathTicket &ticket : m_queue) {
            ticket->cancelled = true;
        }
    }
    stopWorkers();
}

PathTicket PathfindingService::request(SearchRules rules, SearchRequest request) noexcept
{
    PathTicket ticket = std::make_shared<PathJob>();
    ticket->rules = std::move(rules);
    ticket->request = std::move(request);

    queue(ticket);
    return ticket;
}

PathTicket PathfindingService::requestField(SearchRules rules, FlowFieldRequest request) noexcept
{
    PathTicket ticket = std::make_shared<PathJob>();
    ticket->rules = std::move(rules);
    ticket->flowField = true;
    ticket->fieldRequest = std::move(request);
    queue(ticket);
    return ticket;
}

void PathfindingService::queue(const PathTicket &ticket) noexcept
{
    if (m_workers.empty()) {
        ticket->started = true;
        run(*ticket);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (ticket->prepareOnly) {
            m_queue.push_back(ticket);
        } else {
            // Paths are due in a couple of updates, graphs only some time:
            // ahead of the graphs, so a path never waits for one to be built
            // that it doesn't need. The paths come out the same whoever
            // builds what when
            const std::deque<PathTicket>::iterator firstPrepare = std::find_if(m_queue.begin(), m_queue.end(), [](const PathTicket &queued) {
                return queued->prepareOnly;
            });
            m_queue.insert(firstPrepare, ticket);
        }
    }
    m_wakeWorkers.notify_one();
}

PathTicket PathfindingService::prepare(SearchRules rules) noexcept
{
    if (m_workers.empty()) {
        return nullptr; // built by the first search that needs it, which is right here anyway
    }
    PathTicket ticket = std::make_shared<PathJob>();
    ticket->rules = std::move(rules);
    ticket->prepareOnly = true;
    queue(ticket);
    return ticket;
}

SearchResult PathfindingService::take(const PathTicket &ticket) noexcept
{
    if (!ticket) {
        return {};
    }
    finish(ticket);
    std::lock_guard<std::mutex> lock(m_mutex);
    return std::move(ticket->result);
}

std::shared_ptr<const FlowField> PathfindingService::takeField(const PathTicket &ticket) noexcept
{
    if (!ticket) {
        return nullptr;
    }
    finish(ticket);
    std::lock_guard<std::mutex> lock(m_mutex);
    return ticket->field;
}

void PathfindingService::finish(const PathTicket &ticket) noexcept
{
    std::unique_lock<std::mutex> lock(m_mutex);
    if (!ticket->started) {
        // Nobody got to it yet, quicker to do it than to wait
        std::deque<PathTicket>::iterator it = std::find(m_queue.begin(), m_queue.end(), ticket);
        if (it != m_queue.end()) {
            m_queue.erase(it);
        }
        ticket->started = true;
        lock.unlock();
        run(*ticket);
        return;
    }

    m_jobDone.wait(lock, [&ticket]() { return ticket->done; });
}

void PathfindingService::cancel(const PathTicket &ticket) noexcept
{
    if (!ticket) {
        return;
    }
    ticket->cancelled = true;

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!ticket->started) {
        std::deque<PathTicket>::iterator it = std::find(m_queue.begin(), m_queue.end(), ticket);
        if (it != m_queue.end()) {
            m_queue.erase(it);
        }
    }
}

void PathfindingService::setWorkerCount(const int count) noexcept
{
    stopWorkers();

    std::lock_guard<std::mutex> lock(m_mutex);
    m_stopping = false;
    for (int i = 0; i < count; i++) {
        m_workers.emplace_back(&PathfindingService::work, this);
    }
}

void PathfindingService::stopWorkers() noexcept
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
    }
    m_wakeWorkers.notify_all();
    for (std::thread &worker : m_workers) {
        worker.join();
    }
    m_workers.clear();
}

void PathfindingService::work() noexcept
{
    while (true) {
        PathTicket ticket;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wakeWorkers.wait(lock, [this]() { return m_stopping || !m_queue.empty(); });
            // What is queued still gets done, someone is going to take it
            if (m_queue.empty()) {
                return;
            }
            ticket = m_queue.front();
            m_queue.pop_front();
            ticket->started = true;
        }

        run(*ticket);
    }
}

void PathfindingService::run(PathJob &job) noexcept
{
    SearchResult result;
    std::shared_ptr<const FlowField> field;
    if (job.prepareOnly) {
        HierarchicalGraph::forRules(job.rules);
    } else if (job.flowField) {
        field = FlowField::build(job.rules, job.fieldRequest);
    } else if (!job.cancelled) {
        result = HierarchicalGraph::find(s_search, job.rules, job.request);

        // Hemmed in by the units around us, who are going to move: the way
        // past them, they get walked around on the way
        if (!result.reachedGoal && !job.rules.units.empty()) {
            SearchRules open = job.rules;
            open.units.clear();
            SearchResult past = HierarchicalGraph::find(s_search, open, job.request);
            if (past.reachedGoal || result.waypoints.empty()) {
                result = std::move(past);
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        job.result = std::move(result);
        job.field = std::move(field);
        job.done = true;
    }
    m_jobDone.notify_all();
}

} // namespace pathfinding
