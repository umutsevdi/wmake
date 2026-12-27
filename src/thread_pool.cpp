#include "webmake.h"

#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace wm {

ThreadPool::ThreadPool(std::size_t thread_count)
{
    if (thread_count == 0) {
        const unsigned int hw = std::thread::hardware_concurrency();
        thread_count          = hw > 0 ? static_cast<std::size_t>(hw) : 1;
    }

    m_workers.reserve(thread_count);
    for (std::size_t i = 0; i < thread_count; ++i) {
        m_workers.emplace_back([this] { worker_loop(); });
    }
}

ThreadPool::~ThreadPool()
{
    {
        std::scoped_lock lock(m_mutex);
        m_stopping = true;
    }
    m_cv.notify_all();
}

void ThreadPool::enqueue(std::move_only_function<void()> task)
{
    {
        std::scoped_lock lock(m_mutex);
        m_tasks.push(std::move(task));
        ++m_pending;
    }
    m_cv.notify_one();
}

void ThreadPool::wait()
{
    std::unique_lock lock(m_mutex);
    m_done_cv.wait(lock, [this] { return m_pending == 0; });
}

void ThreadPool::worker_loop()
{
    while (true) {
        std::move_only_function<void()> task;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, [this] { return m_stopping || !m_tasks.empty(); });
            if (m_stopping && m_tasks.empty()) {
                return;
            }
            task = std::move(m_tasks.front());
            m_tasks.pop();
        }

        task();

        {
            std::scoped_lock lock(m_mutex);
            --m_pending;
            if (m_pending == 0) {
                m_done_cv.notify_all();
            }
        }
    }
}

} // namespace wm
