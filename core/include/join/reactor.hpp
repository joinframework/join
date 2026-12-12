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
#include <join/function.hpp>
#include <join/thread.hpp>
#include <join/queue.hpp>
#include <join/wheel.hpp>
#include <join/clock.hpp>
#include <join/utils.hpp>

// C++.
#include <atomic>
#include <chrono>
#include <limits>
#include <array>

// C.
#include <sys/epoll.h>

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
            }
            else if (JOIN_UNLIKELY (revents & (EPOLLRDHUP | EPOLLHUP)))
            {
                onClose (fd);
            }
            else if (JOIN_LIKELY (revents & EPOLLIN))
            {
                onReadable (fd);
            }
            else if (revents & EPOLLOUT)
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

        /// friendship with reactor.
        friend class Reactor;
    };

    /**
     * @brief Reactor class.
     */
    class Reactor
    {
    private:
        /// queue size.
        static constexpr size_t _queueSize = 1024;

        /// max events
        static constexpr size_t _maxEvents = 1024;

        /**
         * @brief timer wheel run policy, letting the event loop advance the wheel.
         */
        class WheelPolicy
        {
        public:
            /**
             * @brief create instance.
             * @param reactor reactor advancing the wheel.
             */
            explicit WheelPolicy (Reactor& reactor) noexcept
            : _reactor (reactor)
            {
            }

            /**
             * @brief no-op, the event loop advances the wheel.
             * @param wheel wheel to advance.
             * @param period ignored, the event loop waits until the next event.
             * @return 0.
             */
            template <class Wheel>
            int start ([[maybe_unused]] Wheel& wheel, [[maybe_unused]] std::chrono::nanoseconds period) noexcept
            {
                // do nothing, the event loop advances the wheel.
                return 0;
            }

            /**
             * @brief no-op, the event loop advances the wheel.
             */
            void stop () noexcept
            {
                // do nothing, the event loop advances the wheel.
            }

            /**
             * @brief check if the calling thread is the reactor thread.
             * @return true if called from the reactor thread.
             */
            bool isRunnerThread () const noexcept
            {
                return _reactor.isReactorThread ();
            }

            /**
             * @brief wake the event loop up without waiting for it, so that it advances the wheel.
             * @param wheel wheel to advance.
             * @return 0 on success, -1 if the event loop is not running.
             */
            template <class Wheel>
            int flush ([[maybe_unused]] Wheel& wheel) noexcept
            {
                if (JOIN_UNLIKELY (!_reactor.isRunning ()))
                {
                    return -1;
                }

                _reactor.wakeup ();

                return 0;
            }

        private:
            /**
             * @brief advance the wheel, to be called by the event loop.
             * @param wheel wheel to advance.
             * @return elapsed ticks.
             */
            template <class Wheel>
            static uint64_t advance (Wheel& wheel) noexcept
            {
                return wheel.advance ();
            }

            /**
             * @brief get the epoll_pwait2 timeout.
             * @param wheel wheel to check.
             * @param ts timeout storage.
             * @return ts, nullptr if no timer is armed.
             */
            template <class Wheel>
            static timespec* timeout (const Wheel& wheel, timespec& ts) noexcept
            {
                const std::chrono::nanoseconds next = wheel.next ();

                if (next == std::chrono::nanoseconds::max ())
                {
                    return nullptr;
                }

                ts = toTimespec (next);

                return &ts;
            }

            /// reactor advancing the wheel.
            Reactor& _reactor;

            /// friendship with reactor.
            friend class Reactor;
        };

    public:
        /// function invoked on the reactor thread.
        using InvokeHandler = Function<void (), 64>;

        /// timer wheel, able to arm a timer for every queued command.
        using Wheel = BasicWheel<Monotonic, WheelPolicy, _queueSize, 1'000>;

        /**
         * @brief default constructor.
         */
        Reactor ();

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        Reactor (const Reactor& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        Reactor& operator= (const Reactor& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        Reactor (Reactor&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        Reactor& operator= (Reactor&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~Reactor () noexcept;

        /**
         * @brief add handler to reactor.
         * @param fd file descriptor.
         * @param handler handler pointer.
         * @param wantRead subscribe to read events.
         * @param wantWrite subscribe to write events.
         * @param sync wait for operation completion if true.
         * @return 0 on success, -1 on failure.
         */
        int addHandler (int fd, EventHandler* handler, bool wantRead = true, bool wantWrite = false,
                        bool sync = true) noexcept;

        /**
         * @brief delete handler from reactor.
         * @param handler registered handler.
         * @param sync wait for operation completion if true.
         * @return 0 on success, -1 on failure.
         */
        int delHandler (EventHandler* handler, bool sync = true) noexcept;

        /**
         * @brief invoke a function from the reactor thread.
         * @param fn function to invoke, shall remain valid until invoked.
         * @param sync wait for operation completion if true.
         * @return 0 on success, -1 on failure.
         */
        int invoke (InvokeHandler* fn, bool sync = true) noexcept;

        /**
         * @brief run the event loop (blocking).
         */
        void run ();

        /**
         * @brief stop the event loop, ignored if no event loop is running.
         * @param sync wait for the event loop thread to terminate.
         */
        void stop (bool sync = true) noexcept;

        /**
         * @brief wait for the event loop thread to terminate.
         */
        void waitStopped () const noexcept;

#ifdef JOIN_HAS_NUMA
        /**
         * @brief bind command queue and timer wheel memory to a NUMA node.
         * @param numa NUMA node ID.
         * @return 0 on success, -1 on failure.
         */
        int mbind (int numa) const noexcept;
#endif

        /**
         * @brief lock command queue and timer wheel memory in RAM.
         * @return 0 on success, -1 on failure.
         */
        int mlock () const noexcept;

        /**
         * @brief check if the event loop is running.
         * @return true if the event loop is running.
         */
        bool isRunning () const noexcept;

        /**
         * @brief check if the calling thread is the reactor thread.
         * @return true if called from the reactor thread.
         */
        bool isReactorThread () const noexcept;

        /**
         * @brief get the timer wheel advanced by the event loop.
         * @return timer wheel.
         */
        Wheel& wheel () noexcept
        {
            return _wheel;
        }

    private:
        /**
         * @brief Command type for reactor dispatcher.
         */
        enum class CommandType
        {
            Add,
            Del,
            Invoke,
            Stop
        };

        /**
         * @brief Command for reactor dispatcher.
         */
        struct alignas (64) Command
        {
            CommandType type;
            int fd;
            uint32_t events;
            EventHandler* handler;
            std::atomic<bool>* done;
            std::error_code* errc;
            InvokeHandler* fn;
        };

        /**
         * @brief write command to queue and wake dispatcher.
         * @param cmd command to write.
         * @param sync wait for completion if true.
         * @return 0 on success, -1 on failure.
         */
        int writeCommand (Command&& cmd, bool sync) noexcept;

        /**
         * @brief wake the event loop up, coalesced with the pending wake ups.
         */
        void wakeup () noexcept;

        /**
         * @brief read and process all pending commands from queue.
         */
        void readCommands () noexcept;

        /**
         * @brief process a single command.
         * @param cmd command to process.
         */
        void processCommand (const Command& cmd) noexcept;

        /**
         * @brief register or update handler with epoll.
         * @param fd file descriptor.
         * @param handler handler pointer.
         * @param events epoll event mask.
         * @return 0 on success, -1 on failure.
         */
        int registerHandler (int fd, EventHandler* handler, uint32_t events) noexcept;

        /**
         * @brief unregister handler from epoll.
         * @param handler registered handler.
         * @return 0 on success, -1 on failure.
         */
        int unregisterHandler (EventHandler* handler) noexcept;

        /**
         * @brief add descriptor to epoll.
         * @param fd file descriptor.
         * @param data data reported with the descriptor events.
         * @param events epoll event mask.
         * @return 0 on success, -1 on failure.
         */
        int add (int fd, void* data, uint32_t events) noexcept;

        /**
         * @brief modify descriptor in epoll.
         * @param fd file descriptor.
         * @param data data reported with the descriptor events.
         * @param events epoll event mask.
         * @return 0 on success, -1 on failure.
         */
        int modify (int fd, void* data, uint32_t events) noexcept;

        /**
         * @brief remove descriptor from epoll.
         * @param fd file descriptor.
         * @param data data reported with the descriptor events.
         * @return 0 on success, -1 on failure.
         */
        int remove (int fd, void* data) noexcept;

        /**
         * @brief main event loop running in dispatcher thread.
         */
        void eventLoop ();

        /**
         * @brief wait for events once and visit them.
         * @param timeout wait timeout, nullptr to wait indefinitely.
         * @param visit event visitor.
         */
        template <typename Visitor>
        void poll (const timespec* timeout, Visitor&& visit)
        {
            std::array<epoll_event, _maxEvents> events;

            int eventCount = epoll_pwait2 (_epoll, events.data (), events.size (), timeout, nullptr);

            _dispatched = events.data ();
            _dispatchedCount = eventCount;

            for (int i = 0; i < eventCount; ++i)
            {
                if (JOIN_UNLIKELY (events[i].data.ptr == &_wakeup))
                {
                    readCommands ();
                }
            }

            for (int i = 0; i < eventCount; ++i)
            {
                if (JOIN_LIKELY (events[i].data.ptr != &_wakeup))
                {
                    visit (events[i]);
                }
            }

            _dispatched = nullptr;
            _dispatchedCount = 0;
        }

        /**
         * @brief dispatch a single event to its handler.
         * @param event epoll event.
         */
        void dispatchEvent (const epoll_event& event);

        /// timer wheel advanced by the event loop, built first so that nothing leaks if it throws.
        Wheel _wheel{*this};

        /// eventfd descriptor.
        int _wakeup = -1;

        /// epoll descriptor.
        int _epoll = -1;

        /// coalesce eventfd writes.
        alignas (64) std::atomic<bool> _notified{false};

        /// command queue
        LocalMem::Mpsc::Queue<Command> _commands;

        /// events being dispatched.
        epoll_event* _dispatched = nullptr;

        /// number of events being dispatched.
        int _dispatchedCount = 0;

        /// running flag for dispatcher thread.
        std::atomic<bool> _running{false};

        /// event loop thread ID.
        std::atomic<pid_t> _threadId{Thread::invalidId};
    };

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
         * @brief bind command queue and timer wheel memory to a NUMA node.
         * @param numa NUMA node ID.
         * @return 0 on success, -1 on failure.
         */
        static int mbind (int numa);
#endif

        /**
         * @brief lock command queue and timer wheel memory in RAM.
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
