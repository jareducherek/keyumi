// A small persistent thread pool for splitting a batch of independent matches.
//
// Threads are started once and parked between calls, because a batched step
// is about a millisecond of work and starting threads for each one would cost
// a noticeable share of it. The calling thread works too, so a pool of N
// threads starts N - 1 workers, and a pool of one runs everything inline.
//
// Work is handed out in chunks from a shared counter rather than split
// evenly up front, so a slow core (or a match that happens to be busy) does
// not hold the rest back.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace keyumi {

class WorkerPool {
public:
    using Range = std::function<void(std::size_t begin, std::size_t end)>;

    // `threads` counts the caller; values below one mean one.
    explicit WorkerPool(int threads);
    ~WorkerPool();

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    [[nodiscard]] int threads() const { return static_cast<int>(workers_.size()) + 1; }

    // Calls `fn` over consecutive ranges covering [0, count), at most `grain`
    // long, and returns once every range has run. Ranges run concurrently, so
    // `fn` must only touch what its range owns. Not reentrant. If `fn` throws,
    // on any thread, the ranges not yet started are skipped, the ones under
    // way finish, and the first exception is rethrown here, with the pool
    // ready for the next call.
    void parallel_for(std::size_t count, std::size_t grain, const Range& fn);

    // One per performance core where the platform reports them, else one per core.
    [[nodiscard]] static int default_threads();

private:
    void work();
    void drain();

    std::vector<std::thread> workers_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable finished_;
    std::uint64_t generation_ = 0;
    int busy_ = 0;
    bool stopping_ = false;

    const Range* job_ = nullptr;
    std::exception_ptr failure_;  // the first exception out of `fn` in this call
    std::size_t count_ = 0;
    std::size_t grain_ = 1;
    std::atomic<std::size_t> next_{0};
};

}  // namespace keyumi
