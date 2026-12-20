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

#ifndef JOIN_CORE_CLOCK_HPP
#define JOIN_CORE_CLOCK_HPP

// C++.
#include <stdexcept>
#include <chrono>
#include <mutex>

// C.
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#include <ctime>

namespace join
{
    template <class ClockPolicy>
    class BasicStats;

    struct IoDefaultPolicy;
    struct CompletionVisitor;

    template <typename Backend, typename Visitor>
    class BasicIoLoop;

#ifdef JOIN_HAS_IO_URING
    template <typename IoPolicy>
    class UringIoBackend;

    template <class ClockPolicy, class ProactorType = BasicIoLoop<UringIoBackend<IoDefaultPolicy>, CompletionVisitor>>
    class BasicTimer;
#else
    template <typename IoPolicy>
    class EpollIoBackend;

    template <class ClockPolicy, class ProactorType = BasicIoLoop<EpollIoBackend<IoDefaultPolicy>, CompletionVisitor>>
    class BasicTimer;
#endif

    template <class ClockPolicy>
    class SpinPolicy;

    template <class ClockPolicy, class RunPolicy, size_t Capacity, uint64_t TickNs>
    class BasicWheel;

    /**
     * @brief converts time_point to timespec.
     * @param timePoint the time point to convert.
     * @return timespec structure.
     */
    template <typename Clock, typename Duration>
    struct timespec toTimespec (std::chrono::time_point<Clock, Duration> timePoint)
    {
        auto secs = std::chrono::time_point_cast<std::chrono::seconds> (timePoint);
        auto ns = std::chrono::time_point_cast<std::chrono::nanoseconds> (timePoint) -
                  std::chrono::time_point_cast<std::chrono::nanoseconds> (secs);

        auto scount = secs.time_since_epoch ().count ();
        auto ncount = ns.count ();

        return {.tv_sec = scount, .tv_nsec = ncount};
    }

    /**
     * @brief converts duration to timespec.
     * @param duration the duration to convert.
     * @return timespec structure.
     */
    template <typename Rep, typename Period>
    struct timespec toTimespec (std::chrono::duration<Rep, Period> duration)
    {
        auto secs = std::chrono::duration_cast<std::chrono::seconds> (duration);
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds> (duration - secs);

        auto scount = secs.count ();
        auto ncount = ns.count ();

        return {.tv_sec = scount, .tv_nsec = ncount};
    }

    /**
     * @brief converts timespec to time_point.
     * @param ts timespec structure.
     * @return time point.
     */
    template <class Clock = std::chrono::system_clock>
    typename Clock::time_point toTimePoint (const struct timespec& ts) noexcept
    {
        return typename Clock::time_point (std::chrono::duration_cast<typename Clock::duration> (
            std::chrono::seconds (ts.tv_sec) + std::chrono::nanoseconds (ts.tv_nsec)));
    }

    /**
     * @brief minimal clock type used as a type tag for time_point parameterization.
     */
    struct NanoClock
    {
        using rep = int64_t;
        using period = std::nano;
        using duration = std::chrono::nanoseconds;
        using time_point = std::chrono::time_point<NanoClock>;
        static constexpr bool is_steady = true;
        static time_point now () noexcept = delete;
    };

    /**
     * @brief real-time clock policy.
     */
    class RealTime
    {
    public:
        using Timer = BasicTimer<RealTime>;

        /**
         * @brief default constructor.
         */
        constexpr RealTime () noexcept = default;

        /**
         * @brief get the POSIX clock identifier for this policy.
         * @return CLOCK_REALTIME.
         */
        static constexpr int type () noexcept
        {
            return CLOCK_REALTIME;
        }
    };

    /**
     * @brief monotonic clock policy (stable, adjusted, recommended default).
     */
    class Monotonic
    {
    public:
        using Duration = std::chrono::nanoseconds;
        using TimePoint = std::chrono::time_point<NanoClock>;
        using Stats = BasicStats<Monotonic>;
        using Timer = BasicTimer<Monotonic>;

        template <size_t Capacity, uint64_t TickNs = 100>
        using Wheel = BasicWheel<Monotonic, SpinPolicy<Monotonic>, Capacity, TickNs>;

        /**
         * @brief default constructor.
         */
        constexpr Monotonic () noexcept = default;

        /**
         * @brief get the POSIX clock identifier for this policy.
         * @return CLOCK_MONOTONIC.
         */
        static constexpr int type () noexcept
        {
            return CLOCK_MONOTONIC;
        }

        /**
         * @brief read the current time.
         * @return current time point.
         */
        static TimePoint now () noexcept
        {
            timespec ts{};
            ::clock_gettime (CLOCK_MONOTONIC, &ts);
            return TimePoint (Duration (static_cast<int64_t> (ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec));
        }
    };

    /**
     * @brief raw monotonic clock policy (raw hardware clock, may drift).
     */
    class MonotonicRaw
    {
    public:
        using Duration = std::chrono::nanoseconds;
        using TimePoint = std::chrono::time_point<NanoClock>;
        using Stats = BasicStats<MonotonicRaw>;

        template <size_t Capacity, uint64_t TickNs = 100>
        using Wheel = BasicWheel<MonotonicRaw, SpinPolicy<MonotonicRaw>, Capacity, TickNs>;

        /**
         * @brief default constructor.
         */
        constexpr MonotonicRaw () noexcept = default;

        /**
         * @brief get the POSIX clock identifier for this policy.
         * @return CLOCK_MONOTONIC_RAW.
         */
        static constexpr int type () noexcept
        {
            return CLOCK_MONOTONIC_RAW;
        }

        /**
         * @brief read the current time.
         * @return current time point.
         */
        static TimePoint now () noexcept
        {
            timespec ts{};
            ::clock_gettime (CLOCK_MONOTONIC_RAW, &ts);
            return TimePoint (Duration (static_cast<int64_t> (ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec));
        }
    };

    /**
     * @brief rdtsc clock policy (invariant TSC, CPU pinning, no NTP slewing).
     */
    class Rdtsc
    {
    public:
        using Duration = std::chrono::nanoseconds;
        using TimePoint = std::chrono::time_point<NanoClock>;
        using Stats = BasicStats<Rdtsc>;

        template <size_t Capacity, uint64_t TickNs = 100>
        using Wheel = BasicWheel<Rdtsc, SpinPolicy<Rdtsc>, Capacity, TickNs>;

        /**
         * @brief default constructor.
         * @throw std::runtime_error if the cycle counter is not invariant.
         */
        Rdtsc ()
        {
#if defined(__x86_64__) || defined(__i386__)
            if (!invariant ())
            {
                throw std::runtime_error ("cycle counter is not invariant");  // LCOV_EXCL_LINE
            }
#endif
            calibrate ();
        }

        /**
         * @brief check if the cycle counter is invariant.
         * @return true if invariant.
         */
        static bool invariant () noexcept
        {
#if defined(__x86_64__) || defined(__i386__)
            unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
            if (__get_cpuid_max (0x80000000, nullptr) < 0x80000007)
            {
                return false;  // LCOV_EXCL_LINE
            }
            __cpuid (0x80000007, eax, ebx, ecx, edx);
            return (edx & (1U << 8)) != 0;
#else
            return true;
#endif
        }

        /**
         * @brief calibrate against CLOCK_MONOTONIC, or CNTFRQ on ARM.
         */
        static void calibrate () noexcept
        {
            static std::once_flag flag;

            std::call_once (flag, [] {
#if defined(__aarch64__)
                uint64_t freq;
                __asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(freq));
                cycleToNs () = (1'000'000'000ULL << 32) / freq;
#elif defined(__arm__)
                uint32_t freq;
                __asm__ volatile ("mrc p15, 0, %0, c14, c0, 0" : "=r"(freq));
                cycleToNs () = (1'000'000'000ULL << 32) / freq;
#else
                timespec t0{}, t1{};
                ::clock_gettime (CLOCK_MONOTONIC, &t0);
                const uint64_t c0 = readCycles ();

                const timespec delay{0, 100'000'000};
                ::nanosleep (&delay, nullptr);

                ::clock_gettime (CLOCK_MONOTONIC, &t1);
                const uint64_t c1 = readCycles ();

                const int64_t ns = (t1.tv_sec - t0.tv_sec) * 1'000'000'000LL + (t1.tv_nsec - t0.tv_nsec);
                const uint64_t cycles = c1 - c0;

                cycleToNs () = (static_cast<uint64_t> (ns) << 32) / cycles;
#endif
            });
        }

        /**
         * @brief read the current time, requires calibrate ().
         * @return current time, zero if uncalibrated.
         */
        static TimePoint now () noexcept
        {
#if defined(__SIZEOF_INT128__)
            const uint64_t ns = static_cast<uint64_t> ((static_cast<__uint128_t> (readCycles ()) * cycleToNs ()) >> 32);
#else
            const uint64_t M32 = 0xFFFFFFFFU;

            const uint64_t cycles = readCycles ();
            const uint64_t multiplier = cycleToNs ();

            const uint64_t ch = cycles >> 32;
            const uint64_t cl = cycles & M32;
            const uint64_t mh = multiplier >> 32;
            const uint64_t ml = multiplier & M32;

            const uint64_t ns = ((ch * mh) << 32) + ch * ml + cl * mh + ((cl * ml) >> 32);
#endif
            return TimePoint (Duration (static_cast<int64_t> (ns)));
        }

    private:
        /**
         * @brief read the CPU cycle counter.
         * @return current cycle count.
         */
        static uint64_t readCycles () noexcept
        {
#if defined(__x86_64__) || defined(__i386__)
            uint32_t lo, hi;
            __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
            return (static_cast<uint64_t> (hi) << 32) | lo;
#elif defined(__aarch64__)
            uint64_t val;
            __asm__ volatile ("mrs %0, cntvct_el0" : "=r"(val) : : "memory");
            return val;
#elif defined(__arm__)
            uint64_t val;
            __asm__ volatile ("mrrc p15, 1, %Q0, %R0, c14" : "=r"(val) : : "memory");
            return val;
#else
#error "Rdtsc: unsupported architecture"
#endif
        }

        /**
         * @brief returns the cycle-to-nanosecond multiplier.
         * @return reference to the static multiplier.
         */
        static uint64_t& cycleToNs () noexcept
        {
            static uint64_t value = 0;
            return value;
        }
    };
}

#endif
