#ifndef BLOCKING_QUEUE_H
#define BLOCKING_QUEUE_H

#include <queue>
#include <mutex>
#include <condition_variable>

template <typename T>
class BlockingQueue {
public:
    BlockingQueue() : closed_(false) {}

    // 不允許複製
    BlockingQueue(const BlockingQueue&) = delete;
    BlockingQueue& operator=(const BlockingQueue&) = delete;

    void push(T value) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (closed_) return;
        queue_.push(std::move(value));
        cond_.notify_one();
    }

    // 若 queue 關閉且為空，回傳 false
    bool pop(T& out) {
        std::unique_lock<std::mutex> lock(mutex_);
        cond_.wait(lock, [&] {
            return closed_ || !queue_.empty();
        });

        if (queue_.empty()) return false;

        out = std::move(queue_.front());
        queue_.pop();
        return true;
    }

    void close() {
        std::unique_lock<std::mutex> lock(mutex_);
        closed_ = true;
        cond_.notify_all();
    }

private:
    std::queue<T> queue_;
    std::mutex mutex_;
    std::condition_variable cond_;
    bool closed_;
};

#endif
