// Unit tests for workerlet::HostThread and workerlet::detail::PosixSizedThread.
// Verifies std::thread API parity across all platforms and directly exercises
// PosixSizedThread's explicit 2 MiB stack allocation on Linux/macOS PR builds.

#include "common/host_thread.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <utility>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << std::endl;
        std::exit(1);
    }
}

struct MemberTarget {
    std::atomic<int> total{0};

    void add_values(int a, int b) { total.fetch_add(a + b, std::memory_order_relaxed); }
};

struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    bool open = false;

    void wait() {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [this] { return open; });
    }

    void release() {
        {
            std::lock_guard<std::mutex> lock(mu);
            open = true;
        }
        cv.notify_all();
    }
};

template <typename ThreadType> void test_thread_contract(const char* label) {
    using Id = typename ThreadType::id;
    const unsigned int concurrency = ThreadType::hardware_concurrency();
    (void)concurrency;

    // 1. Default-constructed thread is non-joinable and has default id.
    ThreadType empty;
    require(!empty.joinable(), "default thread must not be joinable");
    require(empty.get_id() == Id(), "default thread must have default id");

    // 2. Lambda dispatch with arguments + move construction + move assignment.
    std::atomic<int> lambda_result{0};
    ThreadType t1(
        [&lambda_result](int x, int y) { lambda_result.store(x * y, std::memory_order_release); },
        6, 7);
    require(t1.joinable(), "started thread must be joinable");
    const Id t1_id = t1.get_id();
    require(t1_id != Id(), "started thread must have non-default id");

    ThreadType t2(std::move(t1));
    require(!t1.joinable() && t1.get_id() == Id(), "moved-from thread must be empty");
    require(t2.joinable() && t2.get_id() == t1_id, "move-constructed thread preserves id");

    ThreadType t3;
    t3 = std::move(t2);
    require(!t2.joinable() && t2.get_id() == Id(), "move-assigned source must be empty");
    require(t3.joinable() && t3.get_id() == t1_id, "move-assigned target preserves id");

    t3.join();
    require(!t3.joinable() && t3.get_id() == Id(), "joined thread must be empty");
    require(lambda_result.load(std::memory_order_acquire) == 42, "lambda result mismatch");

    // 3. Member-function pointer dispatch.
    MemberTarget target;
    ThreadType member_thread(&MemberTarget::add_values, &target, 13, 29);
    require(member_thread.joinable(), "member-function thread must be joinable");
    member_thread.join();
    require(target.total.load(std::memory_order_relaxed) == 42, "member-function result mismatch");

    // 4. swap() between joinable threads and with an empty thread.
    Gate gate;
    std::atomic<int> a_done{0};
    std::atomic<int> b_done{0};
    ThreadType ta([&gate, &a_done] {
        gate.wait();
        a_done.store(1, std::memory_order_release);
    });
    ThreadType tb([&gate, &b_done] {
        gate.wait();
        b_done.store(1, std::memory_order_release);
    });
    const Id id_a = ta.get_id();
    const Id id_b = tb.get_id();
    require(id_a != Id() && id_b != Id() && id_a != id_b,
            "two concurrent threads must have distinct non-default ids");

    ta.swap(tb);
    require(ta.get_id() == id_b && tb.get_id() == id_a, "swap must exchange thread ids");

    ThreadType tc;
    tc.swap(ta);
    require(!ta.joinable() && ta.get_id() == Id(), "swapped-out thread must be empty");
    require(tc.joinable() && tc.get_id() == id_b, "swapped-in thread preserves id");

    gate.release();
    tc.join();
    tb.join();
    require(a_done.load(std::memory_order_acquire) == 1 &&
                b_done.load(std::memory_order_acquire) == 1,
            "swapped threads must run to completion");

    std::cout << "PASS " << label << std::endl;
}

#if !defined(_WIN32)
unsigned int run_512k_stack_probe(unsigned char seed) {
    volatile char buf[512 * 1024];
    for (std::size_t i = 0; i < sizeof(buf); i += 4096) {
        buf[i] = static_cast<char>((seed + (i >> 12)) & 0x7f);
    }
    buf[sizeof(buf) - 1] = static_cast<char>(seed & 0x7f);
    unsigned int sum = 0;
    for (std::size_t i = 0; i < sizeof(buf); i += 4096) {
        sum += static_cast<unsigned char>(buf[i]);
    }
    sum += static_cast<unsigned char>(buf[sizeof(buf) - 1]);
    return sum;
}

void test_posix_sized_thread_stack() {
    test_thread_contract<workerlet::detail::PosixSizedThread>("PosixSizedThread contract");

    std::atomic<unsigned int> checksum{0};
    workerlet::detail::PosixSizedThread stack_thread(
        [&checksum] { checksum.store(run_512k_stack_probe(17), std::memory_order_release); });
    require(stack_thread.joinable(), "stack probe thread must be joinable");
    stack_thread.join();
    require(checksum.load(std::memory_order_acquire) > 0, "512 KiB stack probe checksum mismatch");
    std::cout << "PASS PosixSizedThread 512 KiB stack probe" << std::endl;
}
#endif

} // namespace

int main() {
    test_thread_contract<workerlet::HostThread>("HostThread contract");
#if !defined(_WIN32)
    test_posix_sized_thread_stack();
#endif
    return 0;
}
