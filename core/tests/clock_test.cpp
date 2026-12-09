/**
 * MIT License
 *
 * Copyright (c) 2026 Mathieu Rabine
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
#include <join/clock.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <chrono>

// C.
#include <ctime>

/**
 * @brief Test toTimespec.
 */
TEST (Clock, toTimespec)
{
    auto tp = std::chrono::time_point<std::chrono::system_clock> (std::chrono::seconds (1234));
    timespec ts = join::toTimespec (tp);
    EXPECT_EQ (ts.tv_sec, 1234);
    EXPECT_EQ (ts.tv_nsec, 0);

    tp = std::chrono::time_point<std::chrono::system_clock> (std::chrono::seconds (5) +
                                                             std::chrono::nanoseconds (123456789));
    ts = join::toTimespec (tp);
    EXPECT_EQ (ts.tv_sec, 5);
    EXPECT_EQ (ts.tv_nsec, 123456789);

    tp = std::chrono::time_point<std::chrono::system_clock> (std::chrono::seconds (10) +
                                                             std::chrono::nanoseconds (1500000000));
    ts = join::toTimespec (tp);
    EXPECT_EQ (ts.tv_sec, 11);
    EXPECT_EQ (ts.tv_nsec, 500000000);

    tp = std::chrono::time_point<std::chrono::system_clock> (std::chrono::seconds (10) -
                                                             std::chrono::nanoseconds (200000000));
    ts = join::toTimespec (tp);
    EXPECT_EQ (ts.tv_sec, 9);
    EXPECT_EQ (ts.tv_nsec, 800000000);

    tp = std::chrono::time_point<std::chrono::system_clock> (std::chrono::seconds (10) -
                                                             std::chrono::nanoseconds (1000000000));
    ts = join::toTimespec (tp);
    EXPECT_EQ (ts.tv_sec, 9);
    EXPECT_EQ (ts.tv_nsec, 0);

    tp = std::chrono::time_point<std::chrono::system_clock> (std::chrono::seconds (0));
    ts = join::toTimespec (tp);
    EXPECT_EQ (ts.tv_sec, 0);
    EXPECT_EQ (ts.tv_nsec, 0);

    ts = join::toTimespec (std::chrono::seconds (1234));
    EXPECT_EQ (ts.tv_sec, 1234);
    EXPECT_EQ (ts.tv_nsec, 0);

    ts = join::toTimespec (std::chrono::seconds (5) + std::chrono::nanoseconds (123456789));
    EXPECT_EQ (ts.tv_sec, 5);
    EXPECT_EQ (ts.tv_nsec, 123456789);

    ts = join::toTimespec (std::chrono::milliseconds (1500));
    EXPECT_EQ (ts.tv_sec, 1);
    EXPECT_EQ (ts.tv_nsec, 500000000);

    ts = join::toTimespec (std::chrono::nanoseconds::zero ());
    EXPECT_EQ (ts.tv_sec, 0);
    EXPECT_EQ (ts.tv_nsec, 0);
}

/**
 * @brief Test toTimePoint.
 */
TEST (Clock, toTimePoint)
{
    timespec ts = {.tv_sec = 1234, .tv_nsec = 0};
    ASSERT_EQ (join::toTimePoint (ts), std::chrono::system_clock::time_point (std::chrono::seconds (1234)));

    ts = {.tv_sec = 5, .tv_nsec = 123456789};
    ASSERT_EQ (join::toTimePoint (ts),
               std::chrono::system_clock::time_point (std::chrono::seconds (5) + std::chrono::nanoseconds (123456789)));

    ASSERT_EQ (join::toTimePoint<std::chrono::steady_clock> (ts).time_since_epoch (),
               std::chrono::seconds (5) + std::chrono::nanoseconds (123456789));

    auto tp = std::chrono::system_clock::time_point (std::chrono::seconds (10) + std::chrono::nanoseconds (500000000));
    ASSERT_EQ (join::toTimePoint (join::toTimespec (tp)), tp);
}

/**
 * @brief main function.
 */
int main (int argc, char** argv)
{
    testing::InitGoogleTest (&argc, argv);
    return RUN_ALL_TESTS ();
}
