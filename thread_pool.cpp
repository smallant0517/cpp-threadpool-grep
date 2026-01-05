#include "thread_pool.h"

ThreadPool::ThreadPool(size_t num_threads) : running_(true) {
    for (size_t i = 0; i < num_threads; ++i) {
        workers_.emplace_back([this]() {
            worker_loop();
        });
    }
}

ThreadPool::~ThreadPool() {
    shutdown();
}

void ThreadPool::shutdown() {
    if (!running_) return;

    running_ = false;
    tasks_.close();

    for (auto& t : workers_) {
        if (t.joinable()) {
            t.join();
        }
    }
}

void ThreadPool::worker_loop() {
    std::function<void()> task;
    while (tasks_.pop(task)) {
        task();
    }
}
