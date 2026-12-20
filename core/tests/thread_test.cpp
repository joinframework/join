/**
 * MIT License
 *
 * Copyright (c) 2021 Mathieu Rabine
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

// libjoin.
#include <join/function.hpp>
#include <join/thread.hpp>
#include <join/error.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <cstring>
#include <thread>
#include <vector>

// C.
#include <sys/mman.h>
#include <sys/wait.h>

using join::Invoker;
using join::Thread;

using namespace std::chrono_literals;

/**
 * @brief test call.
 */
TEST (Invoker, call)
{
    join::Function<void (), 64> none;
    EXPECT_EQ (Invoker::call (&none), -1);

    join::Function<void (), 64> procedure = [] () {
    };
    EXPECT_EQ (Invoker::call (&procedure), 0);

    join::Function<int (), 64> function = [] () {
        return 42;
    };
    EXPECT_EQ (Invoker::call (&function), 42);
}

/**
 * @brief test default construction.
 */
TEST (Thread, defaultConstruct)
{
    Thread th;
    EXPECT_FALSE (th.joinable ());
    th.join ();
}

/**
 * @brief test move construction.
 */
TEST (Thread, moveConstruct)
{
    Thread th1;
    EXPECT_FALSE (th1.joinable ());
    Thread th2 (std::move (th1));
    EXPECT_FALSE (th2.joinable ());
    Thread th3 ([] () {
        std::this_thread::sleep_for (10ms);
    });
    EXPECT_TRUE (th3.joinable ());
    Thread th4 (std::move (th3));
    EXPECT_FALSE (th3.joinable ());
    EXPECT_TRUE (th4.joinable ());
    th4.join ();
}

/**
 * @brief test move assignment.
 */
TEST (Thread, moveAssign)
{
    Thread th1, th2, th3, th4;
    EXPECT_FALSE (th1.joinable ());
    th2 = std::move (th1);
    EXPECT_FALSE (th2.joinable ());
    th3 = Thread ([] () {
        std::this_thread::sleep_for (10ms);
    });
    EXPECT_TRUE (th3.joinable ());
    th4 = std::move (th3);
    EXPECT_FALSE (th3.joinable ());
    EXPECT_TRUE (th4.joinable ());
    th4.join ();
}

/**
 * @brief test prefault construction.
 */
TEST (Thread, prefaultConstruct)
{
    size_t resident = 0, total = 0;

    auto measure = [&resident, &total] () {
        pthread_attr_t attr;
        ASSERT_EQ (pthread_getattr_np (pthread_self (), &attr), 0);
        void* addr = nullptr;
        size_t size = 0;
        pthread_attr_getstack (&attr, &addr, &size);
        pthread_attr_destroy (&attr);

        const size_t pageSize = sysconf (_SC_PAGESIZE);
        std::vector<unsigned char> pages ((size + pageSize - 1) / pageSize);
        ASSERT_EQ (mincore (addr, size, pages.data ()), 0);
        resident = 0;
        total = pages.size ();
        for (auto page : pages)
        {
            resident += page & 1;
        }
    };

    Thread th1 (-1, 0, 0, false, measure);
    th1.join ();
    EXPECT_GT (total, 0u);
    EXPECT_LT (resident, total);

    Thread th2 (-1, 0, 0, true, measure);
    th2.join ();
    EXPECT_GT (total, 0u);
    EXPECT_EQ (resident, total);
}

/**
 * @brief test stack size construction.
 */
TEST (Thread, stackSizeConstruct)
{
    const size_t requested = 256 * 1024;
    size_t size = 0;

    Thread th (-1, 0, requested, false, [&size] () {
        pthread_attr_t attr;
        void* addr = nullptr;
        ASSERT_EQ (pthread_getattr_np (pthread_self (), &attr), 0);
        pthread_attr_getstack (&attr, &addr, &size);
        pthread_attr_destroy (&attr);
    });
    th.join ();
    EXPECT_EQ (size, requested);

    auto noop = [] () {
    };
    EXPECT_THROW (Thread (-1, 0, 1, false, noop), std::system_error);
}

/**
 * @brief test affinity.
 */
TEST (Thread, affinity)
{
    Thread th;
    ASSERT_EQ (th.affinity (), -1);
    ASSERT_EQ (th.affinity (0), -1);

    th = Thread (0, 0, [] {
        std::this_thread::sleep_for (std::chrono::seconds (1));
    });
    ASSERT_EQ (th.affinity (), 0);
    th.cancel ();

    th = Thread ([] {
        std::this_thread::sleep_for (std::chrono::seconds (1));
    });
    int ncpu = sysconf (_SC_NPROCESSORS_ONLN);
    ASSERT_EQ (th.affinity (ncpu), -1);
    ASSERT_EQ (th.affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (th.affinity (), 0);
    ASSERT_EQ (th.affinity (-1), 0) << join::lastError.message ();
    ASSERT_EQ (th.affinity (), -1);
    ASSERT_EQ (th.affinity (-2), 0) << join::lastError.message ();
    ASSERT_EQ (th.affinity (), -1);
    for (int i = 0; i < ncpu; ++i)
    {
        ASSERT_EQ (th.affinity (i), 0) << join::lastError.message ();
        ASSERT_EQ (th.affinity (), i);
    }
    th.cancel ();

    ASSERT_EQ (th.affinity (0), -1);
}

/**
 * @brief test priority.
 */
TEST (Thread, priority)
{
    Thread th;
    ASSERT_EQ (th.priority (), 0);
    ASSERT_EQ (th.priority (0), -1);

    th = Thread (-1, 1, [] {
        std::this_thread::sleep_for (std::chrono::seconds (1));
    });
    ASSERT_EQ (th.priority (), 1);
    th.cancel ();

    th = Thread ([] {
        std::this_thread::sleep_for (std::chrono::seconds (1));
    });
    ASSERT_EQ (th.priority (-1), -1);
    ASSERT_EQ (th.priority (100), -1);
    ASSERT_EQ (th.priority (0), 0) << join::lastError.message ();
    ASSERT_EQ (th.priority (), 0);
    ASSERT_EQ (th.priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (th.priority (), 1);
    ASSERT_EQ (th.priority (50), 0) << join::lastError.message ();
    ASSERT_EQ (th.priority (), 50);
    ASSERT_EQ (th.priority (99), 0) << join::lastError.message ();
    ASSERT_EQ (th.priority (), 99);
    ASSERT_EQ (th.priority (0), 0) << join::lastError.message ();
    ASSERT_EQ (th.priority (), 0);
    th.cancel ();

    ASSERT_EQ (th.priority (0), -1);
}

/**
 * @brief test joinable.
 */
TEST (Thread, joinable)
{
    Thread th ([] () {
        std::this_thread::sleep_for (10ms);
    });
    EXPECT_TRUE (th.joinable ());
    th.join ();
    EXPECT_FALSE (th.joinable ());
}

/**
 * @brief test running.
 */
TEST (Thread, running)
{
    Thread th ([] () {
        std::this_thread::sleep_for (10ms);
    });
    EXPECT_TRUE (th.running ());
    std::this_thread::sleep_for (15ms);
    EXPECT_FALSE (th.running ());
    th.join ();
    EXPECT_FALSE (th.running ());
}

/**
 * @brief test tryJoin.
 */
TEST (Thread, tryJoin)
{
    Thread th ([] () {
        std::this_thread::sleep_for (10ms);
    });
    EXPECT_FALSE (th.tryJoin ());
    std::this_thread::sleep_for (15ms);
    EXPECT_TRUE (th.tryJoin ());
    th.join ();
    EXPECT_TRUE (th.tryJoin ());
}

/**
 * @brief test cancel.
 */
TEST (Thread, cancel)
{
    Thread th ([] () {
        std::this_thread::sleep_for (100ms);
    });
    EXPECT_TRUE (th.joinable ());
    th.cancel ();
    EXPECT_FALSE (th.joinable ());
}

/**
 * @brief test swap.
 */
TEST (Thread, swap)
{
    Thread th1, th2 ([] () {
        std::this_thread::sleep_for (10ms);
    });
    ;
    EXPECT_FALSE (th1.joinable ());
    EXPECT_TRUE (th2.joinable ());
    th1.swap (th2);
    EXPECT_TRUE (th1.joinable ());
    EXPECT_FALSE (th2.joinable ());
    th1.join ();
}

/**
 * @brief test currentId.
 */
TEST (Thread, currentId)
{
    const pid_t self = Thread::currentId ();
    ASSERT_EQ (self, static_cast<pid_t> (::syscall (SYS_gettid)));
    ASSERT_EQ (Thread::currentId (), self);

    pid_t other = 0, expected = -1;
    Thread th ([&] () {
        other = Thread::currentId ();
        expected = static_cast<pid_t> (::syscall (SYS_gettid));
    });
    th.join ();
    ASSERT_EQ (other, expected);
    ASSERT_NE (other, self);

    pid_t child = fork ();
    if (child == 0)
    {
        exit ((Thread::currentId () == static_cast<pid_t> (::syscall (SYS_gettid))) ? EXIT_SUCCESS : EXIT_FAILURE);
    }
    ASSERT_NE (child, -1) << strerror (errno);
    int status = -1;
    waitpid (child, &status, 0);
    ASSERT_TRUE (WIFEXITED (status));
    ASSERT_EQ (WEXITSTATUS (status), EXIT_SUCCESS);
}

/**
 * @brief test id.
 */
TEST (Thread, id)
{
    Thread th;
    ASSERT_EQ (th.id (), Thread::invalidId);

    std::atomic<pid_t> tid{Thread::invalidId};
    th = Thread ([&tid] () {
        tid.store (Thread::currentId ());
        std::this_thread::sleep_for (100ms);
    });
    while (tid.load () == Thread::invalidId)
    {
        std::this_thread::yield ();
    }
    ASSERT_EQ (th.id (), tid.load ());
    ASSERT_NE (th.id (), Thread::currentId ());

    th.join ();
    ASSERT_EQ (th.id (), Thread::invalidId);
}

/**
 * @brief test handle.
 */
TEST (Thread, handle)
{
    Thread th;
    ASSERT_EQ (th.handle (), pthread_t{});

    th = Thread ([] {
        std::this_thread::sleep_for (std::chrono::seconds (1));
    });
    ASSERT_NE (th.handle (), pthread_t{});
    ASSERT_EQ (th.handle (), th.handle ());

    th.cancel ();

    ASSERT_EQ (th.handle (), pthread_t{});
}

/**
 * @brief main function.
 */
int main (int argc, char** argv)
{
    testing::InitGoogleTest (&argc, argv);
    return RUN_ALL_TESTS ();
}
