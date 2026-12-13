#include "keyumi/worker_pool.hpp"

#include <algorithm>
#include <utility>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

namespace keyumi {

WorkerPool::WorkerPool(int threads) {
    const int workers = std::max(threads, 1) - 1;
    workers_.reserve(static_cast<std::size_t>(workers));
    for (int i = 0; i < workers; ++i) workers_.emplace_back([this] { work(); });
}

WorkerPool::~WorkerPool() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    for (std::thread& worker : workers_) worker.join();
}

void WorkerPool::drain() {
    const Range& fn = *job_;
    for (;;) {
        const std::size_t begin = next_.fetch_add(grain_, std::memory_order_relaxed);
        if (begin >= count_) return;
        try {
            fn(begin, std::min(begin + grain_, count_));
        } catch (...) {
            // The first failure is kept for parallel_for to throw, once every
            // thread is out of the job, and the ranges nobody has started are
            // given up: the call has failed whatever they would do.
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!failure_) failure_ = std::current_exception();
            }
            next_.store(count_, std::memory_order_relaxed);
            return;
        }
    }
}

void WorkerPool::work() {
    std::uint64_t seen = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [&] { return stopping_ || generation_ != seen; });
            if (stopping_) return;
            seen = generation_;
        }
        drain();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (--busy_ == 0) finished_.notify_one();
        }
    }
}

void WorkerPool::parallel_for(std::size_t count, std::size_t grain, const Range& fn) {
    if (count == 0) return;
    grain = std::max<std::size_t>(grain, 1);
    if (workers_.empty() || count <= grain) {
        fn(0, count);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        job_ = &fn;
        count_ = count;
        grain_ = grain;
        next_.store(0, std::memory_order_relaxed);
        busy_ = static_cast<int>(workers_.size());
        ++generation_;
    }
    wake_.notify_all();
    drain();

    // Even when a range failed: the workers are still in `fn`, which belongs
    // to the caller, and the pool has to be idle before the next call.
    std::unique_lock<std::mutex> lock(mutex_);
    finished_.wait(lock, [&] { return busy_ == 0; });
    job_ = nullptr;
    if (failure_) {
        const std::exception_ptr failure = std::exchange(failure_, nullptr);
        lock.unlock();
        std::rethrow_exception(failure);
    }
}

int WorkerPool::default_threads() {
#if defined(__APPLE__)
    // A batched step stops getting faster past the performance cores, so the
    // efficiency cores are left to everything else.
    int performance = 0;
    std::size_t size = sizeof(performance);
    if (sysctlbyname("hw.perflevel0.physicalcpu", &performance, &size, nullptr, 0) == 0 && performance > 0) {
        return performance;
    }
#endif
    const unsigned cores = std::thread::hardware_concurrency();
    return cores == 0 ? 1 : static_cast<int>(cores);
}

}  // namespace keyumi
