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

#ifndef JOIN_CORE_IO_POLICY_HPP
#define JOIN_CORE_IO_POLICY_HPP

// Libraries.
#ifdef JOIN_HAS_IO_URING
#include <liburing.h>
#endif

// C.
#include <cstdint>

namespace join
{
    /**
     * @brief default I/O policy.
     */
    struct IoDefaultPolicy
    {
        /// maximum number of operations in flight.
        static constexpr uint32_t sqEntries = 256;

#ifdef JOIN_HAS_IO_URING
        /// io_uring setup flags.
        static constexpr uint32_t flags = IORING_SETUP_COOP_TASKRUN | IORING_SETUP_TASKRUN_FLAG;
#endif
    };

#ifdef JOIN_HAS_IO_URING
    /**
     * @brief hybrid I/O policy (spin, yield then sleep).
     */
    struct IoHybridPolicy
    {
        /// maximum number of operations in flight.
        static constexpr uint32_t sqEntries = 256;

        /// io_uring setup flags.
        static constexpr uint32_t flags = IORING_SETUP_COOP_TASKRUN | IORING_SETUP_TASKRUN_FLAG;

        /// spin duration in nanoseconds.
        static constexpr uint64_t spinNs = 10'000;

        /// yield duration in nanoseconds.
        static constexpr uint64_t yieldNs = 100'000;

        /// sleep duration in nanoseconds.
        static constexpr uint64_t sleepNs = 0;

        /// timer tick in nanoseconds.
        static constexpr uint64_t tickNs = 100;
    };

    /**
     * @brief kernel submission queue polling I/O policy.
     */
    struct IoSqpollPolicy
    {
        /// maximum number of operations in flight.
        static constexpr uint32_t sqEntries = 256;

        /// io_uring setup flags.
        static constexpr uint32_t flags = IORING_SETUP_SQPOLL;

        /// kernel polling thread idle time in milliseconds.
        static constexpr uint32_t sqThreadIdle = 2000;

        /// spin duration in nanoseconds.
        static constexpr uint64_t spinNs = 10'000;

        /// yield duration in nanoseconds.
        static constexpr uint64_t yieldNs = 100'000;

        /// sleep duration in nanoseconds.
        static constexpr uint64_t sleepNs = 0;

        /// timer tick in nanoseconds.
        static constexpr uint64_t tickNs = 100;
    };

    template <typename T>
    inline constexpr bool has_sqpoll_v = (T::flags & IORING_SETUP_SQPOLL) != 0;

    template <typename T>
    inline constexpr bool has_cq_entries_v = requires { T::cqEntries; };

    template <typename T>
    inline constexpr bool has_sq_thread_idle_v = requires { T::sqThreadIdle; };

    template <typename T>
    inline constexpr bool has_sq_thread_cpu_v = requires { T::sqThreadCpu; };
#endif

    template <typename T>
    inline constexpr bool has_spin_v = requires { T::spinNs; };

    template <typename T>
    inline constexpr uint64_t spin_ns_v = 10'000;

    template <typename T>
        requires has_spin_v<T>
    inline constexpr uint64_t spin_ns_v<T> = T::spinNs;

    template <typename T>
    inline constexpr bool has_yield_ns_v = requires { T::yieldNs; };

    template <typename T>
    inline constexpr uint64_t yield_ns_v = 100'000;

    template <typename T>
        requires has_yield_ns_v<T>
    inline constexpr uint64_t yield_ns_v<T> = T::yieldNs;

    template <typename T>
    inline constexpr bool has_sleep_ns_v = requires { T::sleepNs; };

    template <typename T>
    inline constexpr uint64_t sleep_ns_v = 0;

    template <typename T>
        requires has_sleep_ns_v<T>
    inline constexpr uint64_t sleep_ns_v<T> = T::sleepNs;

    template <typename T>
    inline constexpr bool has_fixed_buffer_v = requires {
        T::fixedBufferCount;
        T::fixedBufferSize;
    };

    template <typename T>
    inline constexpr uint32_t fixed_buffer_count_v = 0;

    template <typename T>
        requires has_fixed_buffer_v<T>
    inline constexpr uint32_t fixed_buffer_count_v<T> = T::fixedBufferCount;

    template <typename T>
    inline constexpr uint32_t fixed_buffer_size_v = 0;

    template <typename T>
        requires has_fixed_buffer_v<T>
    inline constexpr uint32_t fixed_buffer_size_v<T> = T::fixedBufferSize;

    template <typename T>
    inline constexpr bool has_tick_ns_v = requires { T::tickNs; };

    template <typename T>
    inline constexpr uint64_t tick_ns_v = 1'000;

    template <typename T>
        requires has_tick_ns_v<T>
    inline constexpr uint64_t tick_ns_v<T> = T::tickNs;
}

#endif
