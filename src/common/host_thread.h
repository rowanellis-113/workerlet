#ifndef WORKERLET_COMMON_HOST_THREAD_H
#define WORKERLET_COMMON_HOST_THREAD_H

#include <cstddef>
#include <thread>

#if defined(__linux__) && !defined(__GLIBC__)
#include <cerrno>
#include <exception>
#include <functional>
#include <memory>
#include <pthread.h>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>
#endif

namespace workerlet {

// Alpine / musl libc defaults pthread stack size to 128 KiB, which is too
// small for Host background threads running Boost.Asio/Beast, OpenSSL TLS
// handshakes, JSON parsing, or managed deploy/recovery pipelines.
// On non-glibc Linux (musl), HostThread allocates an explicit 2 MiB stack via
// pthread_attr_setstacksize(); on glibc, macOS, and Windows (where OS thread
// stacks are already >= 1 MiB) it aliases std::thread directly with zero
// overhead.
inline constexpr std::size_t kHostThreadStackBytes = 2u * 1024u * 1024u;

#if defined(__linux__) && !defined(__GLIBC__)

class HostThread {
  public:
    HostThread() noexcept = default;

    HostThread(const HostThread&) = delete;
    HostThread& operator=(const HostThread&) = delete;

    HostThread(HostThread&& other) noexcept : handle_(other.handle_), joinable_(other.joinable_) {
        other.handle_ = {};
        other.joinable_ = false;
    }

    HostThread& operator=(HostThread&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        if (joinable_) {
            std::terminate();
        }
        handle_ = other.handle_;
        joinable_ = other.joinable_;
        other.handle_ = {};
        other.joinable_ = false;
        return *this;
    }

    template <typename Fn, typename... Args,
              typename = std::enable_if_t<!std::is_same_v<std::decay_t<Fn>, HostThread>>>
    explicit HostThread(Fn&& fn, Args&&... args) {
        using DecayedFn = std::decay_t<Fn>;
        using DecayedTuple = std::tuple<std::decay_t<Args>...>;
        struct TaskImpl final : TaskBase {
            DecayedFn fn;
            DecayedTuple args;
            TaskImpl(Fn&& f, Args&&... a)
                : fn(std::forward<Fn>(f)), args(std::forward<Args>(a)...) {}
            void run() override { std::apply(std::move(fn), std::move(args)); }
        };
        std::unique_ptr<TaskBase> task(
            new TaskImpl(std::forward<Fn>(fn), std::forward<Args>(args)...));

        pthread_attr_t attr;
        int rc = pthread_attr_init(&attr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_attr_init");
        }
        rc = pthread_attr_setstacksize(&attr, kHostThreadStackBytes);
        if (rc != 0) {
            pthread_attr_destroy(&attr);
            throw std::system_error(rc, std::generic_category(), "pthread_attr_setstacksize");
        }
        pthread_t tid{};
        rc = pthread_create(&tid, &attr, &HostThread::trampoline, task.get());
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_create");
        }
        task.release();
        handle_ = tid;
        joinable_ = true;
    }

    ~HostThread() {
        if (joinable_) {
            std::terminate();
        }
    }

    bool joinable() const noexcept { return joinable_; }

    void join() {
        if (!joinable_) {
            throw std::system_error(EINVAL, std::generic_category(), "HostThread::join");
        }
        const pthread_t tid = handle_;
        joinable_ = false;
        handle_ = {};
        const int rc = pthread_join(tid, nullptr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_join");
        }
    }

    bool is_current_thread() const noexcept {
        return joinable_ && pthread_equal(handle_, pthread_self()) != 0;
    }

    static unsigned int hardware_concurrency() noexcept {
        return std::thread::hardware_concurrency();
    }

  private:
    struct TaskBase {
        virtual ~TaskBase() = default;
        virtual void run() = 0;
    };

    static void* trampoline(void* raw) noexcept {
        std::unique_ptr<TaskBase> task(static_cast<TaskBase*>(raw));
        try {
            task->run();
        } catch (...) {
            std::terminate();
        }
        return nullptr;
    }

    pthread_t handle_{};
    bool joinable_ = false;
};

#else

using HostThread = std::thread;

#endif

} // namespace workerlet

#endif // WORKERLET_COMMON_HOST_THREAD_H
