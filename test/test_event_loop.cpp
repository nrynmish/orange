#include <gtest/gtest.h>
#include <tether/event_loop.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <thread>

using namespace tether;

TEST(EventLoopTest, RunsPostedWorkOnTheLoopThread) {
    EpollEventLoop loop;
    std::atomic<int> ran{0};
    std::thread::id loop_thread;

    std::thread poster([&] {
        loop.post([&] { ++ran; });
        loop.post([&] {
            ++ran;
            loop_thread = std::this_thread::get_id();
            loop.stop();
        });
    });

    loop.run();
    poster.join();

    EXPECT_EQ(ran.load(), 2);
    EXPECT_EQ(loop_thread, std::this_thread::get_id());
}

TEST(EventLoopTest, RunsWorkPostedBeforeRun) {
    EpollEventLoop loop;
    bool ran = false;

    loop.post([&] {
        ran = true;
        loop.stop();
    });
    loop.run();

    EXPECT_TRUE(ran);
}

// A signal can land before the loop runs. The daemon once ignored such a SIGTERM and had to be killed.
TEST(EventLoopTest, AStopBeforeRunIsNotForgotten) {
    EpollEventLoop loop;
    loop.stop();
    loop.run();
    SUCCEED();
}

TEST(EventLoopTest, RunsAgainAfterItWasStopped) {
    EpollEventLoop loop;
    loop.stop();
    loop.run();
    bool ran = false;
    loop.post([&] {
        ran = true;
        loop.stop();
    });
    loop.run();
    EXPECT_TRUE(ran);
}

TEST(EventLoopTest, AStopFromAnotherThreadWakesAnIdleLoop) {
    EpollEventLoop loop;
    std::thread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        loop.stop();
    });
    loop.run();
    stopper.join();
    SUCCEED();
}

namespace {
    EpollEventLoop* g_signalled = nullptr;
}

// The kernel hands a process-wide signal to any thread, so epoll_wait() on the loop thread is not interrupted.
TEST(EventLoopTest, ASignalHandledOnAnotherThreadWakesAnIdleLoop) {
    EpollEventLoop loop;
    g_signalled = &loop;
    const auto previous = std::signal(SIGUSR1, +[](int) { g_signalled->stop(); });
    std::thread signalled([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        std::raise(SIGUSR1);
    });
    loop.run();
    signalled.join();
    std::signal(SIGUSR1, previous);
    g_signalled = nullptr;
    SUCCEED();
}
