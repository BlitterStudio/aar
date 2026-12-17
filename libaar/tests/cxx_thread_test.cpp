// The C++ thread support library on libaar's cooperative threads, run by
// tests/cxx_runtime_test.sh under tests/loader.c, built with -std=c++20.
// Checks std::thread, std::mutex and its timed and recursive forms,
// std::shared_mutex, std::condition_variable (also a timed wait on
// steady_clock), std::async with launch::async and a future, std::call_once,
// std::jthread with a stop_token, <semaphore>, <latch> and <barrier>,
// sleep_for, exceptions thrown and caught on two threads at once, and on A32
// thread_local objects with a constructor and a destructor. Prints
// "cxx_threads PASS" when everything held.
//
// SPDX-License-Identifier: MIT
#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <future>
#include <latch>
#include <mutex>
#include <semaphore>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "aar/app.h"
#include "aar/note.h"

AAR_NOTE(0, 0, 0, 0)

using namespace std::chrono_literals;

static int failures;

#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);   \
            failures++;                                           \
        }                                                         \
    } while (0)

static void test_threads_and_mutexes()
{
    std::mutex m;
    int counter = 0;
    int inside = 0;
    int max_inside = 0;
    std::vector<std::thread> threads;

    for (int i = 0; i < 3; i++) {
        threads.emplace_back([&] {
            for (int j = 0; j < 20; j++) {
                std::lock_guard<std::mutex> hold(m);
                max_inside = std::max(max_inside, ++inside);
                counter++;
                std::this_thread::yield();
                inside--;
            }
        });
    }
    for (auto &t : threads)
        t.join();
    CHECK(counter == 60);
    CHECK(max_inside == 1);
    CHECK(std::thread::hardware_concurrency() == 1);

    std::recursive_mutex rm;
    rm.lock();
    CHECK(rm.try_lock());
    std::thread([&] { CHECK(!rm.try_lock()); }).join();
    rm.unlock();
    rm.unlock();

    std::timed_mutex tm;
    std::thread holder([&] {
        std::lock_guard<std::timed_mutex> hold(tm);
        std::this_thread::sleep_for(50ms);
    });
    std::this_thread::yield();
    auto start = std::chrono::steady_clock::now();
    CHECK(!tm.try_lock_for(10ms));
    CHECK(std::chrono::steady_clock::now() - start >= 10ms);
    CHECK(tm.try_lock_for(2s));
    tm.unlock();
    holder.join();

    std::shared_mutex sm;
    int readers = 0;
    int max_readers = 0;
    std::vector<std::thread> shared;
    for (int i = 0; i < 3; i++) {
        shared.emplace_back([&] {
            std::shared_lock<std::shared_mutex> hold(sm);
            max_readers = std::max(max_readers, ++readers);
            std::this_thread::yield();
            readers--;
        });
    }
    shared.emplace_back([&] {
        std::unique_lock<std::shared_mutex> hold(sm);
        CHECK(readers == 0);
    });
    for (auto &t : shared)
        t.join();
    CHECK(max_readers == 3);
}

static void test_conditions_and_futures()
{
    std::mutex m;
    std::condition_variable cv;
    bool ready = false;
    int got = 0;

    std::thread consumer([&] {
        std::unique_lock<std::mutex> lock(m);
        cv.wait(lock, [&] { return ready; });
        got = 42;
    });
    {
        std::lock_guard<std::mutex> hold(m);
        ready = true;
    }
    cv.notify_one();
    consumer.join();
    CHECK(got == 42);

    std::unique_lock<std::mutex> lock(m);
    auto start = std::chrono::steady_clock::now();
    CHECK(cv.wait_for(lock, 20ms) == std::cv_status::timeout);
    auto took = std::chrono::steady_clock::now() - start;
    CHECK(took >= 20ms && took < 520ms);
    lock.unlock();

    auto future = std::async(std::launch::async, [] {
        std::this_thread::sleep_for(5ms);
        return std::string("from async");
    });
    CHECK(future.get() == "from async");

    std::promise<int> promise;
    std::future<int> value = promise.get_future();
    std::thread setter([&] { promise.set_value(7); });
    CHECK(value.get() == 7);
    setter.join();

    std::once_flag once;
    int once_runs = 0;
    std::vector<std::thread> callers;
    for (int i = 0; i < 3; i++) {
        callers.emplace_back([&] {
            std::call_once(once, [&] {
                std::this_thread::yield();
                once_runs++;
            });
        });
    }
    for (auto &t : callers)
        t.join();
    CHECK(once_runs == 1);
}

static void test_cxx20()
{
    int ticks = 0;
    std::jthread worker([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            ticks++;
            std::this_thread::sleep_for(1ms);
        }
    });
    std::this_thread::sleep_for(10ms);
    worker.request_stop();
    worker.join();
    CHECK(ticks > 0);

    std::counting_semaphore<4> sem(0);
    std::thread poster([&] {
        for (int i = 0; i < 3; i++) {
            std::this_thread::yield();
            sem.release();
        }
    });
    for (int i = 0; i < 3; i++)
        sem.acquire();
    poster.join();
    CHECK(!sem.try_acquire());

    std::latch done(3);
    std::atomic<int> phases{0};
    std::barrier sync(3, [&]() noexcept { phases++; });
    std::vector<std::thread> group;
    for (int i = 0; i < 3; i++) {
        group.emplace_back([&] {
            sync.arrive_and_wait();
            sync.arrive_and_wait();
            done.count_down();
        });
    }
    done.wait();
    for (auto &t : group)
        t.join();
    CHECK(phases == 2);

    auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(20ms);
    CHECK(std::chrono::steady_clock::now() - start >= 20ms);
}

// One thread holds a caught exception while another throws and catches its
// own: the exception state of the C++ runtime is per thread.
static void test_exceptions()
{
    std::mutex m;
    std::condition_variable cv;
    int stage = 0;
    std::string first;
    std::string second;

    std::thread a([&] {
        try {
            throw std::runtime_error("from a");
        } catch (const std::runtime_error &) {
            std::unique_lock<std::mutex> lock(m);
            stage = 1;
            cv.notify_all();
            cv.wait(lock, [&] { return stage == 2; });
            try {
                throw;
            } catch (const std::runtime_error &again) {
                first = again.what();
            }
        }
    });
    std::thread b([&] {
        std::unique_lock<std::mutex> lock(m);
        cv.wait(lock, [&] { return stage == 1; });
        try {
            throw std::logic_error("from b");
        } catch (const std::logic_error &e) {
            second = e.what();
        }
        stage = 2;
        cv.notify_all();
    });
    a.join();
    b.join();
    CHECK(first == "from a");
    CHECK(second == "from b");
    CHECK(!std::current_exception());
}

#if defined(__arm__)
static int constructed;
static int destructed;

struct PerThread {
    int value = 5;
    PerThread() { constructed++; }
    ~PerThread() { destructed++; }
};

static thread_local PerThread per_thread;
static thread_local int plain = 9;

static void test_thread_local()
{
    per_thread.value = 50;
    plain = 90;
    std::vector<std::thread> threads;
    for (int i = 1; i <= 2; i++) {
        threads.emplace_back([i] {
            CHECK(per_thread.value == 5);
            CHECK(plain == 9);
            per_thread.value = i;
            plain = i * 10;
            std::this_thread::yield();
            CHECK(per_thread.value == i);
            CHECK(plain == i * 10);
        });
    }
    for (auto &t : threads)
        t.join();
    CHECK(constructed == 3);
    CHECK(destructed == 2);
    CHECK(per_thread.value == 50);
    CHECK(plain == 90);
}
#else
static void test_thread_local()
{
}
#endif

extern "C" int aar_main(int, char **)
{
    test_threads_and_mutexes();
    test_conditions_and_futures();
    test_cxx20();
    test_exceptions();
    test_thread_local();
    if (failures == 0)
        std::puts("cxx_threads PASS");
    return failures ? 1 : 0;
}
