#ifndef WORKERLET_COMMON_HOST_THREAD_H
#define WORKERLET_COMMON_HOST_THREAD_H

#include <cstddef>
#include <thread>

#if !defined(_WIN32)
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

#if !defined(_WIN32)

namespace detail {

class PosixSizedThread {
  public:
    class id {
      public:
        id() noexcept = default;

        bool operator==(const id& other) const noexcept {
            if (!valid_ && !other.valid_) {
                return true;
            }
            if (valid_ != other.valid_) {
                return false;
            }
            return pthread_equal(handle_, other.handle_) != 0;
        }

        bool operator!=(const id& other) const noexcept { return !(*this == other); }

      private:
        friend class PosixSizedThread;
        explicit id(pthread_t handle) noexcept : handle_(handle), valid_(true) {}

        pthread_t handle_{};
        bool valid_ = false;
    };

    PosixSizedThread() noexcept = default;

    PosixSizedThread(const PosixSizedThread&) = delete;
    PosixSizedThread& operator=(const PosixSizedThread&) = delete;

    PosixSizedThread(PosixSizedThread&& other) noexcept
        : handle_(other.handle_), joinable_(other.joinable_) {
        other.handle_ = {};
        other.joinable_ = false;
    }

    PosixSizedThread& operator=(PosixSizedThread&& other) noexcept {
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
              typename = std::enable_if_t<!std::is_same_v<std::decay_t<Fn>, PosixSizedThread>>>
    explicit PosixSizedThread(Fn&& fn, Args&&... args) {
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
        rc = pthread_create(&tid, &attr, &PosixSizedThread::trampoline, task.get());
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_create");
        }
        task.release();
        handle_ = tid;
        joinable_ = true;
    }

    ~PosixSizedThread() {
        if (joinable_) {
            std::terminate();
        }
    }

    bool joinable() const noexcept { return joinable_; }

    id get_id() const noexcept { return joinable_ ? id(handle_) : id(); }

    void swap(PosixSizedThread& other) noexcept {
        std::swap(handle_, other.handle_);
        std::swap(joinable_, other.joinable_);
    }

    void join() {
        if (!joinable_) {
            throw std::system_error(EINVAL, std::generic_category(), "PosixSizedThread::join");
        }
        const pthread_t tid = handle_;
        joinable_ = false;
        handle_ = {};
        const int rc = pthread_join(tid, nullptr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_join");
        }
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

inline void swap(PosixSizedThread& lhs, PosixSizedThread& rhs) noexcept { lhs.swap(rhs); }

} // namespace detail

#endif // !defined(_WIN32)

#if defined(__linux__) && !defined(__GLIBC__)
using HostThread = detail::PosixSizedThread;
#else
using HostThread = std::thread;
#endif

} // namespace workerlet

#endif // WORKERLET_COMMON_HOST_THREAD_H
