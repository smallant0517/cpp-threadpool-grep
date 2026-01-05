#ifndef THREAD_POOL_H
#define THREAD_POOL_H

#include "blocking_queue.h"
#include <vector>
#include <thread>
#include <functional>
#include <future>

class ThreadPool {
public:
    explicit ThreadPool(size_t num_threads);
    ~ThreadPool();

    // 提交任務，回傳 future
    template <typename F>
    auto submit(F task) -> std::future<decltype(task())> {
        using ReturnType = decltype(task());

        auto packaged =
            std::make_shared<std::packaged_task<ReturnType()>>(task);

        std::future<ReturnType> result = packaged->get_future();

        tasks_.push([packaged]() {
            (*packaged)();
        });

        return result;
    }

    void shutdown();

private:
    void worker_loop();

    BlockingQueue<std::function<void()>> tasks_;
    std::vector<std::thread> workers_;
    bool running_;
};

#endif
