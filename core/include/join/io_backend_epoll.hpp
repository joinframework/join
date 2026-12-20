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

#ifndef JOIN_CORE_IO_BACKEND_EPOLL_HPP
#define JOIN_CORE_IO_BACKEND_EPOLL_HPP

// libjoin.
#include <join/utils.hpp>
#include <join/error.hpp>

// C++.
#include <system_error>
#include <utility>
#include <array>

// C.
#include <sys/eventfd.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <cstdint>
#include <cerrno>
#include <ctime>

namespace join
{
    /**
     * @brief epoll backend, reporting descriptor readiness.
     */
    template <typename IoPolicy>
    class EpollBackend final
    {
    public:
        /// backend policy.
        using Policy = IoPolicy;

        /// backend completing submitted operations.
        static constexpr bool completion = false;

        /**
         * @brief create instance.
         * @throw std::system_error if setup fails.
         */
        EpollBackend ()
        : _wakeup (::eventfd (0, EFD_NONBLOCK | EFD_CLOEXEC))
        , _epoll (::epoll_create1 (EPOLL_CLOEXEC))
        {
            if (_wakeup == -1)
            {
                // LCOV_EXCL_START
                int err = errno;
                if (_epoll != -1)
                {
                    ::close (_epoll);
                }
                throw std::system_error (err, std::system_category (), "eventfd failed");
                // LCOV_EXCL_STOP
            }

            if (_epoll == -1)
            {
                // LCOV_EXCL_START
                int err = errno;
                ::close (_wakeup);
                throw std::system_error (err, std::system_category (), "epoll_create1 failed");
                // LCOV_EXCL_STOP
            }

            if (add (_wakeup, &_wakeup, EPOLLIN) == -1)
            {
                // LCOV_EXCL_START
                ::close (_epoll);
                ::close (_wakeup);
                throw std::system_error (lastError, "epoll_ctl failed");
                // LCOV_EXCL_STOP
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        EpollBackend (const EpollBackend& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        EpollBackend (EpollBackend&& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        EpollBackend& operator= (const EpollBackend& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        EpollBackend& operator= (EpollBackend&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~EpollBackend () noexcept
        {
            ::close (_epoll);
            ::close (_wakeup);
        }

        /**
         * @brief prepare the backend for the event loop.
         */
        void start () noexcept
        {
        }

        /**
         * @brief release the backend from the event loop.
         */
        void stop () noexcept
        {
        }

        /**
         * @brief add descriptor.
         * @param fd file descriptor.
         * @param data data reported with the descriptor events.
         * @param events epoll event mask.
         * @return 0 on success, -1 on failure.
         */
        int add (int fd, void* data, uint32_t events) noexcept
        {
            epoll_event ev = {};
            ev.events = events;
            ev.data.ptr = data;

            if (JOIN_UNLIKELY (::epoll_ctl (_epoll, EPOLL_CTL_ADD, fd, &ev) == -1))
            {
                lastError = std::make_error_code (static_cast<std::errc> (errno));
                return -1;
            }

            return 0;
        }

        /**
         * @brief modify descriptor.
         * @param fd file descriptor.
         * @param data data reported with the descriptor events.
         * @param events epoll event mask.
         * @return 0 on success, -1 on failure.
         */
        int modify (int fd, void* data, uint32_t events) noexcept
        {
            epoll_event ev = {};
            ev.events = events;
            ev.data.ptr = data;

            if (JOIN_UNLIKELY (::epoll_ctl (_epoll, EPOLL_CTL_MOD, fd, &ev) == -1))
            {
                // LCOV_EXCL_START
                lastError = std::make_error_code (static_cast<std::errc> (errno));
                return -1;
                // LCOV_EXCL_STOP
            }

            return 0;
        }

        /**
         * @brief remove descriptor, also from the events being dispatched.
         * @param fd file descriptor.
         * @param data data reported with the descriptor events.
         * @return 0 on success, -1 on failure.
         */
        int remove (int fd, void* data) noexcept
        {
            int err = ::epoll_ctl (_epoll, EPOLL_CTL_DEL, fd, nullptr);
            if (JOIN_UNLIKELY (err == -1))
            {
                // LCOV_EXCL_START
                lastError = std::make_error_code (static_cast<std::errc> (errno));
                // LCOV_EXCL_STOP
            }

            for (int i = 0; i < _dispatchedCount; ++i)
            {
                if (_dispatched[i].data.ptr == data)
                {
                    _dispatched[i].data.ptr = nullptr;
                }
            }

            return err;
        }

        /**
         * @brief visit the ready descriptors without waiting.
         * @param visit visitor called with registered data and events.
         * @return number of events.
         */
        template <typename Visitor>
        int poll (Visitor&& visit) noexcept
        {
            timespec zero = {};
            return wait (&zero, std::forward<Visitor> (visit));
        }

        /**
         * @brief wait for ready descriptors once and visit them.
         * @param timeout wait timeout, nullptr to wait indefinitely.
         * @param visit visitor called with registered data and events.
         * @return number of events.
         */
        template <typename Visitor>
        int wait (const timespec* timeout, Visitor&& visit) noexcept
        {
            std::array<epoll_event, _maxEvents> events;

            int eventCount = ::epoll_pwait2 (_epoll, events.data (), events.size (), timeout, nullptr);

            _dispatched = events.data ();
            _dispatchedCount = eventCount;

            for (int i = 0; i < eventCount; ++i)
            {
                if (JOIN_UNLIKELY (events[i].data.ptr == &_wakeup))
                {
                    uint64_t value;
                    [[maybe_unused]] ssize_t nread = ::read (_wakeup, &value, sizeof (value));
                    continue;
                }

                void* data = events[i].data.ptr;
                uint32_t ready = events[i].events;

                if (JOIN_LIKELY (data != nullptr))
                {
                    visit (data, ready);
                }
            }

            _dispatched = nullptr;
            _dispatchedCount = 0;

            return eventCount;
        }

        /**
         * @brief wake the event loop up.
         * @return 0 on success, -1 on failure.
         */
        int notify () noexcept
        {
            uint64_t value = 1;
            return (::write (_wakeup, &value, sizeof (uint64_t)) == -1) ? -1 : 0;
        }

        /**
         * @brief check if work is pending.
         * @return false, readiness never leaves work pending.
         */
        bool pending () const noexcept
        {
            return false;
        }

    private:
        /// max events.
        static constexpr size_t _maxEvents = 1024;

        /// eventfd descriptor.
        int _wakeup = -1;

        /// epoll descriptor.
        int _epoll = -1;

        /// events being dispatched.
        epoll_event* _dispatched = nullptr;

        /// number of events being dispatched.
        int _dispatchedCount = 0;
    };
}

#endif
