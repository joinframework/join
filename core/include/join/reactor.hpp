/**
 * MIT License
 *
 * Copyright (c) 2022 Mathieu Rabine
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


#ifndef JOIN_CORE_REACTOR_HPP
#define JOIN_CORE_REACTOR_HPP

// libjoin.
#include <join/io_backend_epoll.hpp>
#include <join/io_loop.hpp>
#include <join/utils.hpp>
#include <join/error.hpp>

// C++.
#include <system_error>

// C.
#include <sys/epoll.h>
#include <cstdint>

namespace join
{
    /**
     * @brief Event handler interface class.
     */
    class EventHandler
    {
    public:
        /**
         * @brief create instance.
         */
        EventHandler () = default;

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        EventHandler (const EventHandler& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        EventHandler& operator= (const EventHandler& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        EventHandler (EventHandler&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        EventHandler& operator= (EventHandler&& other) = delete;

        /**
         * @brief destroy instance.
         */
        virtual ~EventHandler () = default;

    protected:
        /**
         * @brief method called when events are reported on handle.
         * @param fd file descriptor.
         * @param revents events reported by the reactor.
         */
        virtual void onEvent (int fd, uint32_t revents)
        {
            if (JOIN_UNLIKELY (revents & EPOLLERR))
            {
                onError (fd);
                return;
            }

            if (JOIN_UNLIKELY (revents & (EPOLLRDHUP | EPOLLHUP)))
            {
                onClose (fd);
                return;
            }

            if (revents & EPOLLIN)
            {
                onReadable (fd);
            }

            if (revents & EPOLLOUT)
            {
                onWriteable (fd);
            }
        }

        /**
         * @brief method called when data are ready to be read on handle.
         * @param fd file descriptor.
         */
        virtual void onReadable ([[maybe_unused]] int fd)
        {
            // do nothing.
        }

        /**
         * @brief method called when data are ready to be written on handle.
         * @param fd file descriptor.
         */
        virtual void onWriteable ([[maybe_unused]] int fd)
        {
            // do nothing.
        }

        /**
         * @brief method called when handle was closed by the peer.
         * @param fd file descriptor.
         */
        virtual void onClose ([[maybe_unused]] int fd)
        {
            // do nothing.
        }

        /**
         * @brief method called when an error occurred on handle.
         * @param fd file descriptor.
         */
        virtual void onError ([[maybe_unused]] int fd)
        {
            // do nothing.
        }

    private:
        /// registered handle.
        int _handle = -1;

        /// friendship with event visitor.
        friend struct EventVisitor;
    };

    /**
     * @brief event visitor, running the event handlers of the reactor.
     */
    struct EventVisitor
    {
        /// handler type.
        using Handler = EventHandler;

        /**
         * @brief register or update handler.
         * @param backend epoll backend.
         * @param fd file descriptor.
         * @param handler handler pointer.
         * @param events epoll event mask.
         * @return 0 on success, -1 on failure.
         */
        template <typename Backend>
        static int add (Backend& backend, int fd, EventHandler* handler, uint32_t events) noexcept
        {
            if (JOIN_UNLIKELY (handler == nullptr))
            {
                lastError = make_error_code (Errc::InvalidParam);
                return -1;
            }

            if (JOIN_UNLIKELY (fd < 0))
            {
                lastError = std::make_error_code (std::errc::bad_file_descriptor);
                return -1;
            }

            if (JOIN_UNLIKELY (events == 0))
            {
                lastError = make_error_code (Errc::InvalidParam);
                return -1;
            }

            if (JOIN_UNLIKELY ((handler->_handle != -1) && (handler->_handle != fd)))
            {
                lastError = make_error_code (Errc::InUse);
                return -1;
            }

            int err =
                (handler->_handle == -1) ? backend.add (fd, handler, events) : backend.modify (fd, handler, events);
            if (JOIN_UNLIKELY (err == -1))
            {
                return -1;  // LCOV_EXCL_LINE
            }

            handler->_handle = fd;

            return 0;
        }

        /**
         * @brief unregister handler.
         * @param backend epoll backend.
         * @param handler registered handler.
         * @return 0 on success, -1 on failure.
         */
        template <typename Backend>
        static int remove (Backend& backend, EventHandler* handler) noexcept
        {
            if (JOIN_UNLIKELY (handler == nullptr))
            {
                lastError = make_error_code (Errc::InvalidParam);
                return -1;
            }

            if (JOIN_UNLIKELY (handler->_handle == -1))
            {
                lastError = std::make_error_code (std::errc::no_such_file_or_directory);
                return -1;
            }

            int err = backend.remove (handler->_handle, handler);
            handler->_handle = -1;

            return err;
        }

        /**
         * @brief run the handler of a ready descriptor.
         * @param data registered handler.
         * @param events ready events.
         */
        static void visit (void* data, uint32_t events) noexcept
        {
            EventHandler* handler = static_cast<EventHandler*> (data);
            handler->onEvent (handler->_handle, events);
        }
    };

    extern template class BasicIoLoop<EpollBackend<IoDefaultPolicy>, EventVisitor>;

    /// reactor over epoll.
    using Reactor = BasicIoLoop<EpollBackend<IoDefaultPolicy>, EventVisitor>;

    /**
     * @brief Convenience class that owns a Reactor running on a dedicated background thread.
     */
    class ReactorThread
    {
    public:
        /**
         * @brief get the global Reactor instance.
         * @return reference to the singleton Reactor.
         */
        static Reactor& reactor ();

        /**
         * @brief set reactor thread affinity.
         * @param core thread core affinity (-1 to disable pinning).
         * @return 0 on success, -1 on failure.
         */
        static int affinity (int core);

        /**
         * @brief get reactor thread affinity.
         * @return affinity or -1 if not pinned.
         */
        static int affinity ();

        /**
         * @brief set reactor thread priority.
         * @param prio thread priority (0 = SCHED_OTHER, 1-99 = SCHED_FIFO).
         * @return 0 on success, -1 on failure.
         */
        static int priority (int prio);

        /**
         * @brief get reactor thread priority.
         * @return priority.
         */
        static int priority ();

        /**
         * @brief get the handle of the reactor thread.
         * @return reactor thread handle.
         */
        static pthread_t handle ();

#ifdef JOIN_HAS_NUMA
        /**
         * @brief bind command queue memory to a NUMA node.
         * @param numa NUMA node ID.
         * @return 0 on success, -1 on failure.
         */
        static int mbind (int numa);
#endif

        /**
         * @brief lock command queue memory in RAM.
         * @return 0 on success, -1 on failure.
         */
        static int mlock ();

    private:
        /**
         * @brief get the singleton ReactorThread instance.
         * @return reference to the singleton ReactorThread.
         */
        static ReactorThread& instance ();

        /**
         * @brief construct the ReactorThread and start the event loop thread.
         */
        ReactorThread ();

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        ReactorThread (const ReactorThread& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        ReactorThread& operator= (const ReactorThread& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        ReactorThread (ReactorThread&& other) noexcept = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        ReactorThread& operator= (ReactorThread&& other) noexcept = delete;

        /**
         * @brief destroy the ReactorThread and cleanly shut down the event loop.
         */
        ~ReactorThread ();

        /// Reactor instance.
        Reactor _reactor;

        /// Background thread.
        Thread _dispatcher;
    };
}

#endif
