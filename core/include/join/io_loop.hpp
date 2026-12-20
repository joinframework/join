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

#ifndef JOIN_CORE_IO_LOOP_HPP
#define JOIN_CORE_IO_LOOP_HPP

// libjoin.
#include <join/io_descriptor.hpp>
#include <join/io_operation.hpp>
#include <join/io_policy.hpp>
#include <join/function.hpp>
#include <join/backoff.hpp>
#include <join/memory.hpp>
#include <join/thread.hpp>
#include <join/queue.hpp>
#include <join/wheel.hpp>
#include <join/clock.hpp>
#include <join/error.hpp>
#include <join/utils.hpp>

// C++.
#include <system_error>
#include <chrono>
#include <atomic>

// C.
#include <sys/prctl.h>
#include <sys/epoll.h>
#include <cstdint>
#include <cerrno>
#include <ctime>

namespace join
{
    /**
     * @brief event loop over an I/O backend.
     */
    template <typename Backend, typename Visitor>
    class BasicIoLoop
    {
    public:
        /// function invoked on the event loop thread.
        using InvokeHandler = Function<int (), 64>;

        /// handler notified by the event loop.
        using Handler = typename Visitor::Handler;

        /// deadline of an operation.
        using TimePoint = std::chrono::steady_clock::time_point;

        /// I/O policy.
        using IoPolicy = typename Backend::Policy;

        static_assert (sleep_ns_v<IoPolicy> == 0 || tick_ns_v<IoPolicy> >= sleep_ns_v<IoPolicy>,
                       "tick must not be finer than the backoff sleep");

        /// timer wheel, able to arm a deadline for every operation in flight.
        using Wheel = BasicWheel<Monotonic, LoopPolicy<BasicIoLoop>, IoPolicy::sqEntries, tick_ns_v<IoPolicy>>;

        /**
         * @brief create instance.
         * @throw std::system_error if setup fails.
         */
        BasicIoLoop ()
        : _commands (IoPolicy::sqEntries)
        {
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        BasicIoLoop (const BasicIoLoop& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        BasicIoLoop (BasicIoLoop&& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        BasicIoLoop& operator= (const BasicIoLoop& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        BasicIoLoop& operator= (BasicIoLoop&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~BasicIoLoop () noexcept
        {
            stop (true);
        }

        /**
         * @brief add or update an event handler.
         * @param fd file descriptor.
         * @param handler handler pointer.
         * @param events epoll event mask.
         * @param sync wait for operation completion if true.
         * @return 0 on success, -1 on failure.
         */
        int addHandler (int fd, Handler* handler, uint32_t events = EPOLLIN | EPOLLRDHUP, bool sync = true) noexcept
            requires (!Backend::completion)
        {
            if (isLoopThread ())
            {
                return Visitor::add (_backend, fd, handler, events);
            }

            return writeCommand ({.type = CommandType::Add, .fd = fd, .events = events, .handler = handler}, sync);
        }

        /**
         * @brief delete an event handler.
         * @param handler registered handler.
         * @param sync wait for operation completion if true.
         * @return 0 on success, -1 on failure.
         */
        int delHandler (Handler* handler, bool sync = true) noexcept
            requires (!Backend::completion)
        {
            if (isLoopThread ())
            {
                return Visitor::remove (_backend, handler);
            }

            return writeCommand ({.type = CommandType::Del, .handler = handler}, sync);
        }

        /**
         * @brief submit an operation.
         * @param op operation to submit.
         * @param flush flush pending submissions to the kernel.
         * @param sync wait for the submission.
         * @return 0 on success, -1 on failure.
         */
        int submit (IoOperation& op, bool flush = false, bool sync = false) noexcept
            requires Backend::completion
        {
            return submit (op, TimePoint::max (), flush, sync);
        }

        /**
         * @brief submit an operation, cancelled after the given duration.
         * @param op operation to submit.
         * @param timeout maximum time granted to the operation.
         * @param flush flush pending submissions to the kernel.
         * @param sync wait for the submission.
         * @return 0 on success, -1 on failure.
         */
        int submit (IoOperation& op, std::chrono::nanoseconds timeout, bool flush = false, bool sync = false) noexcept
            requires Backend::completion
        {
            return submit (op, std::chrono::steady_clock::now () + timeout, flush, sync);
        }

        /**
         * @brief submit an operation, cancelled at the given time point.
         * @param op operation to submit.
         * @param deadline time point at which to give up, max to wait indefinitely.
         * @param flush flush pending submissions to the kernel.
         * @param sync wait for the submission.
         * @return 0 on success, -1 on failure.
         */
        int submit (IoOperation& op, TimePoint deadline, bool flush = false, bool sync = false) noexcept
            requires Backend::completion
        {
            if (isLoopThread ())
            {
                return submitOperation (op, deadline, flush);
            }

            return writeCommand ({.type = CommandType::Submit, .op = &op, .flush = flush, .deadline = deadline}, sync);
        }

        /**
         * @brief cancel an operation.
         * @param op operation to cancel.
         * @param flush flush pending submissions to the kernel.
         * @param sync wait for the cancellation.
         * @return 0 on success, -1 on failure.
         */
        int cancel (IoOperation& op, bool flush = false, bool sync = false) noexcept
            requires Backend::completion
        {
            if (isLoopThread ())
            {
                return cancelOperation (op, flush);
            }

            return writeCommand ({.type = CommandType::Cancel, .op = &op, .flush = flush}, sync);
        }

        /**
         * @brief flush pending submissions to the kernel.
         * @param sync wait for the flush.
         * @return 0 on success, -1 on failure.
         */
        int flush (bool sync = false) noexcept
            requires Backend::completion
        {
            if (isLoopThread ())
            {
                return _backend.flush ();
            }

            return writeCommand ({.type = CommandType::Flush, .op = nullptr}, sync);
        }

        /**
         * @brief invoke a function on the event loop thread.
         * @param fn function to invoke.
         * @param sync wait for the function to return.
         * @return 0 on success, -1 on failure.
         */
        int invoke (InvokeHandler* fn, bool sync = true) noexcept
        {
            if (isLoopThread ())
            {
                return Invoker::call (fn);
            }

            return writeCommand ({.type = CommandType::Invoke, .fn = fn}, sync);
        }

        /**
         * @brief run the event loop.
         */
        void run ()
        {
            _threadId.store (Thread::currentId (), std::memory_order_release);

            const int slack = prctl (PR_GET_TIMERSLACK, 0, 0, 0, 0);
            prctl (PR_SET_TIMERSLACK, 1UL, 0, 0, 0);

            _running.store (true, std::memory_order_release);
            _backend.start ();
            eventLoop ();

            prctl (PR_SET_TIMERSLACK, static_cast<unsigned long> (slack), 0, 0, 0);

            _threadId.store (Thread::invalidId, std::memory_order_release);
        }

        /**
         * @brief stop the event loop.
         * @param sync wait for the event loop to stop.
         */
        void stop (bool sync = true) noexcept
        {
            if (isLoopThread ())
            {
                _running.store (false, std::memory_order_release);
                _backend.stop ();
                return;
            }

            if (JOIN_UNLIKELY (!isRunning ()))
            {
                return;
            }

            writeCommand ({.type = CommandType::Stop, .op = nullptr}, false);

            if (JOIN_LIKELY (sync))
            {
                waitStopped ();
            }
        }

        /**
         * @brief wait until the event loop is stopped.
         */
        void waitStopped () const noexcept
        {
            Backoff backoff;

            while (_threadId.load (std::memory_order_acquire) != Thread::invalidId)
            {
                backoff ();
            }
        }

        /**
         * @brief check if the event loop is running.
         * @return true if the event loop is running.
         */
        bool isRunning () const noexcept
        {
            return _threadId.load (std::memory_order_acquire) != Thread::invalidId;
        }

        /**
         * @brief check if the calling thread is the event loop thread.
         * @return true if called from the event loop thread.
         */
        bool isLoopThread () const noexcept
        {
            return _threadId.load (std::memory_order_acquire) == Thread::currentId ();
        }

        /**
         * @brief suspend an operation, holding back its completions until resumed.
         * @param op operation to suspend.
         */
        void suspend (IoOperation& op) noexcept
            requires Backend::completion
        {
            Backoff backoff;

            for (;;)  // LCOV_EXCL_LINE
            {
                IoOperation::State expected = op.state.load (std::memory_order_acquire);

                if ((expected == IoOperation::State::Idle) || (expected == IoOperation::State::Submitted))
                {
                    if (op.state.compare_exchange_weak (expected, IoOperation::State::Suspended,
                                                        std::memory_order_acquire, std::memory_order_relaxed))
                    {
                        op.resume = expected;
                        return;
                    }
                }
                else if ((expected == IoOperation::State::Busy) && isLoopThread ())
                {
                    return;
                }

                backoff ();  // LCOV_EXCL_LINE
            }
        }

        /**
         * @brief resume a suspended operation.
         * @param op operation to resume.
         * @param handler new completion handler.
         */
        void resume (IoOperation& op, Handler& handler) noexcept
            requires Backend::completion
        {
            op.handler = &handler;

            IoOperation::State expected = IoOperation::State::Suspended;
            op.state.compare_exchange_strong (expected, op.resume, std::memory_order_release,
                                              std::memory_order_relaxed);
        }

        /**
         * @brief detach a descriptor and cancel its pending operations, waiting for completion.
         * @param descriptor descriptor to detach, before closing its handle.
         * @return 0 on success, -1 on failure.
         */
        int detach (IoDescriptor& descriptor) noexcept
            requires Backend::completion
        {
            if (isLoopThread () || !isRunning ())
            {
                return _backend.detach (descriptor);
            }

            return writeCommand ({.type = CommandType::Detach, .descriptor = &descriptor}, true);
        }

        /**
         * @brief get the registered I/O buffers.
         * @return registered I/O buffers.
         */
        auto& fixedBuffer () noexcept
            requires has_fixed_buffer_v<IoPolicy>
        {
            return _backend.fixedBuffer ();
        }

        /**
         * @brief register a provided buffer ring.
         * @param group buffer group id.
         * @param arena arena owning the buffers, reserved until the ring is unregistered, must outlive the event loop.
         * @return 0 on success, -1 on failure.
         */
        template <size_t Count, size_t Size>
        int registerBufferRing (uint16_t group, LocalMem::SlabAllocator<Count, Size>& arena)
            requires Backend::completion
        {
            if (JOIN_UNLIKELY (!isRunning ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            InvokeHandler fn = [this, group, &arena] () {
                return _backend.bufferRings ().registerBuffer (group, arena);
            };

            return invoke (&fn);
        }

        /**
         * @brief register a provided buffer ring under the lowest free group id.
         * @param arena arena owning the buffers, reserved until the ring is unregistered, must outlive the event loop.
         * @return group id on success, -1 on failure.
         */
        template <size_t Count, size_t Size>
        int registerBufferRing (LocalMem::SlabAllocator<Count, Size>& arena)
            requires Backend::completion
        {
            if (JOIN_UNLIKELY (!isRunning ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            int group = -1;

            InvokeHandler fn = [this, &arena, &group] () {
                group = _backend.bufferRings ().registerBuffer (arena);
                if (group == -1)
                {
                    return -1;
                }
                return 0;
            };

            if (invoke (&fn) == -1)
            {
                return -1;
            }

            return group;
        }

        /**
         * @brief unregister a provided buffer ring.
         * @param group buffer group id.
         * @return 0 on success, -1 on failure.
         */
        int unregisterBufferRing (uint16_t group) noexcept
            requires Backend::completion
        {
            if (JOIN_UNLIKELY (!isRunning ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            InvokeHandler fn = [this, group] () {
                return _backend.bufferRings ().unregisterBuffer (group);
            };

            return invoke (&fn);
        }

#ifdef JOIN_HAS_NUMA
        /**
         * @brief bind command queue memory to a NUMA node.
         * @param numa NUMA node ID.
         * @return 0 on success, -1 on failure.
         */
        int mbind (int numa) const noexcept
        {
            if (_wheel.mbind (numa) == -1)
            {
                return -1;  // LCOV_EXCL_LINE
            }

            return _commands.mbind (numa);
        }
#endif

        /**
         * @brief lock command queue memory in RAM.
         * @return 0 on success, -1 on failure.
         */
        int mlock () const noexcept
        {
            if (_wheel.mlock () == -1)
            {
                return -1;  // LCOV_EXCL_LINE
            }

            return _commands.mlock ();
        }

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
         * @brief command type.
         */
        enum class CommandType
        {
            Add,    /**< add an event handler. */
            Del,    /**< delete an event handler. */
            Submit, /**< submit an operation. */
            Cancel, /**< cancel an operation. */
            Flush,  /**< flush pending submissions. */
            Detach, /**< detach a descriptor. */
            Invoke, /**< invoke a function. */
            Stop,   /**< stop the event loop. */
        };

        /**
         * @brief command sent to the event loop thread.
         */
        struct alignas (64) Command
        {
            CommandType type = CommandType::Stop; /**< command type. */
            int fd = -1;                          /**< file descriptor to watch. */
            uint32_t events = 0;                  /**< events to watch. */

            union
            {
                IoOperation* op = nullptr; /**< operation to submit or cancel. */
                InvokeHandler* fn;         /**< function to invoke. */
                IoDescriptor* descriptor;  /**< descriptor to detach. */
                Handler* handler;          /**< handler to add or delete. */
            };

            bool flush = false;                     /**< flush pending submissions. */
            TimePoint deadline = TimePoint::max (); /**< deadline of the submitted operation. */
            std::atomic<bool>* done = nullptr;      /**< set when the command is processed. */
            std::error_code* errc = nullptr;        /**< command error. */
        };

        static_assert (sizeof (Command) == 64, "command must fit a cache line");

        /**
         * @brief write command to queue and wake the event loop up.
         * @param cmd command to write.
         * @param sync wait for the command to be processed.
         * @return 0 on success, -1 on failure.
         */
        int writeCommand (Command&& cmd, bool sync) noexcept
        {
            std::atomic<bool> done{false};
            std::error_code errc;

            if (sync)
            {
                cmd.done = &done;
                cmd.errc = &errc;
            }

            if (JOIN_UNLIKELY (_commands.push (cmd) == -1))
            {
                return -1;  // LCOV_EXCL_LINE
            }

            wakeup ();

            if (sync)
            {
                Backoff backoff;
                while (!done.load (std::memory_order_acquire))
                {
                    backoff ();
                }

                if (JOIN_UNLIKELY (errc))
                {
                    lastError = errc;
                    return -1;
                }
            }

            return 0;
        }

        /**
         * @brief read and process the pending commands.
         * @return number of commands processed.
         */
        int readCommands () noexcept
        {
            Command cmd;
            int count = 0;

            while (_commands.tryPop (cmd) == 0)
            {
                processCommand (cmd);
                ++count;
            }

            return count;
        }

        /**
         * @brief process a command.
         * @param cmd command to process.
         */
        void processCommand (const Command& cmd) noexcept
        {
            int err = 0;

            switch (cmd.type)
            {
                case CommandType::Add:
                    if constexpr (!Backend::completion)
                    {
                        err = Visitor::add (_backend, cmd.fd, cmd.handler, cmd.events);
                    }
                    break;

                case CommandType::Del:
                    if constexpr (!Backend::completion)
                    {
                        err = Visitor::remove (_backend, cmd.handler);
                    }
                    break;

                case CommandType::Submit:
                    if constexpr (Backend::completion)
                    {
                        err = submitOperation (*cmd.op, cmd.deadline, cmd.flush);
                        if (JOIN_UNLIKELY ((err == -1) && (cmd.done == nullptr) && !cmd.op->queued))
                        {
                            Visitor::visit (*cmd.op, -lastError.default_error_condition ().value ());
                        }
                    }
                    break;

                case CommandType::Cancel:
                    if constexpr (Backend::completion)
                    {
                        err = cancelOperation (*cmd.op, cmd.flush);
                    }
                    break;

                case CommandType::Flush:
                    if constexpr (Backend::completion)
                    {
                        err = _backend.flush ();
                    }
                    break;

                case CommandType::Detach:
                    if constexpr (Backend::completion)
                    {
                        err = detach (*cmd.descriptor);
                    }
                    break;

                case CommandType::Invoke:
                    err = Invoker::call (cmd.fn);
                    break;

                case CommandType::Stop:
                    _running.store (false, std::memory_order_release);
                    _backend.stop ();
                    break;
            }

            if (JOIN_UNLIKELY (cmd.done != nullptr))
            {
                if (err != 0)
                {
                    *cmd.errc = lastError;
                }

                cmd.done->store (true, std::memory_order_release);
            }
        }

        /**
         * @brief event loop wake up state.
         */
        enum class WakeupState : uint8_t
        {
            Sleeping, /**< the event loop may sleep, a wake up is required. */
            Waking,   /**< a wake up is in flight. */
            Spinning, /**< the event loop is awake and polls the commands. */
        };

        /**
         * @brief wake the event loop up if it may sleep, coalesced with the pending wake ups.
         */
        void wakeup () noexcept
        {
            if constexpr (has_spin_v<IoPolicy>)
            {
                return;
            }

            WakeupState state = _wakeupState.load (std::memory_order_seq_cst);
            if (state != WakeupState::Sleeping)
            {
                return;
            }

            if (_wakeupState.compare_exchange_strong (state, WakeupState::Waking, std::memory_order_relaxed))
            {
                if (JOIN_UNLIKELY (_backend.notify () == -1))
                {
                    _wakeupState.store (WakeupState::Sleeping, std::memory_order_relaxed);  // LCOV_EXCL_LINE
                }
            }
        }

        /**
         * @brief submit an operation on the event loop thread.
         * @param op operation to submit.
         * @param deadline time point at which to give up, max to wait indefinitely.
         * @param flush flush pending submissions to the kernel.
         * @return 0 on success, -1 on failure.
         */
        int submitOperation (IoOperation& op, TimePoint deadline, bool flush) noexcept
            requires Backend::completion
        {
            Backoff backoff;

            while (JOIN_UNLIKELY (op.state.load (std::memory_order_acquire) == IoOperation::State::Suspended))
            {
                backoff ();  // LCOV_EXCL_LINE
            }

            op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            if (JOIN_UNLIKELY ((op.descriptor == nullptr) || (op.descriptor->handle () < 0)))
            {
                resetOperation (op);
                lastError = std::make_error_code (std::errc::bad_file_descriptor);
                return -1;
            }

            if (JOIN_UNLIKELY (op.queued))
            {
                lastError = std::make_error_code (std::errc::device_or_resource_busy);
                return -1;
            }

            if (JOIN_UNLIKELY (!_running.load (std::memory_order_relaxed)))
            {
                resetOperation (op);
                lastError = std::make_error_code (std::errc::operation_canceled);
                return -1;
            }

            if (JOIN_UNLIKELY ((deadline != TimePoint::max ()) && (arm (op, deadline) == -1)))
            {
                resetOperation (op);
                return -1;
            }

            if (JOIN_UNLIKELY (_backend.submit (op) == -1))
            {
                resetOperation (op);
                return -1;
            }

            op.queued = true;

            if (JOIN_UNLIKELY (flush))
            {
                return _backend.flush ();
            }

            return 0;
        }

        /**
         * @brief cancel an operation on the event loop thread.
         * @param op operation to cancel.
         * @param flush flush pending submissions to the kernel.
         * @return 0 on success, -1 on failure.
         */
        int cancelOperation (IoOperation& op, bool flush) noexcept
            requires Backend::completion
        {
            IoOperation::State state = op.state.load (std::memory_order_acquire);

            if (JOIN_UNLIKELY ((state == IoOperation::State::Idle) || (state == IoOperation::State::Busy)))
            {
                lastError = make_error_code (Errc::NotFound);
                return -1;
            }

            if (JOIN_UNLIKELY (_backend.cancel (op) == -1))
            {
                return -1;
            }

            if (JOIN_UNLIKELY (flush))
            {
                return _backend.flush ();
            }

            return 0;
        }

        /**
         * @brief return a failed submission to idle.
         * @param op operation.
         */
        void resetOperation (IoOperation& op) noexcept
            requires Backend::completion
        {
            disarm (op);

            IoOperation::State expected = IoOperation::State::Submitted;
            // LCOV_EXCL_START
            if (!op.state.compare_exchange_strong (expected, IoOperation::State::Idle, std::memory_order_release,
                                                   std::memory_order_relaxed) &&
                (expected != IoOperation::State::Busy))
            {
                op.resume = IoOperation::State::Idle;
            }
            // LCOV_EXCL_STOP
        }

        /**
         * @brief arm the deadline of an operation.
         * @param op operation.
         * @param deadline time point at which the operation is cancelled.
         * @return 0 on success, -1 on failure.
         */
        int arm (IoOperation& op, TimePoint deadline) noexcept
            requires Backend::completion
        {
            if (JOIN_UNLIKELY (op.multishot || op.linked))
            {
                lastError = make_error_code (Errc::InvalidParam);
                return -1;
            }

            int timer = _wheel.setOneShot (Monotonic::TimePoint (deadline.time_since_epoch ()), [this, &op] () {
                expire (op);
            });
            if (JOIN_UNLIKELY (timer == -1))
            {
                return -1;
            }

            op.timer = timer;

            return 0;
        }

        /**
         * @brief cancel an operation whose deadline expired.
         * @param op operation.
         */
        void expire (IoOperation& op) noexcept
            requires Backend::completion
        {
            op.timer = -op.timer;
            cancelOperation (op, true);
        }

        /**
         * @brief release the deadline of an operation.
         * @param op operation.
         */
        void disarm (IoOperation& op) noexcept
            requires Backend::completion
        {
            if (op.timer > 0)
            {
                _wheel.cancel (op.timer);
            }

            op.timer = 0;
        }

        /**
         * @brief dispatch a completion, held back while the operation is suspended.
         * @param op operation.
         * @param result operation result.
         */
        void dispatch (IoOperation& op, int result) noexcept
            requires Backend::completion
        {
            Backoff backoff;
            bool more = op.more;

            for (;;)
            {
                IoOperation::State expected = op.state.load (std::memory_order_acquire);

                if (expected == IoOperation::State::Suspended)
                {
                    backoff ();
                    continue;
                }

                if (more || op.state.compare_exchange_weak (expected, IoOperation::State::Busy,
                                                            std::memory_order_acquire, std::memory_order_relaxed))
                {
                    break;
                }
            }

            op.queued = more;

            if (JOIN_UNLIKELY (op.timer != 0))
            {
                if ((op.timer < 0) && (result == -ECANCELED))
                {
                    result = -ETIMEDOUT;
                }

                disarm (op);
            }

            Visitor::visit (op, result);
        }

        /**
         * @brief dispatch a ready descriptor.
         * @param data registered data.
         * @param events ready events.
         */
        void dispatch (void* data, uint32_t events) noexcept
            requires (!Backend::completion)
        {
            Visitor::visit (data, events);
        }

        /**
         * @brief main event loop running in the event loop thread.
         */
        void eventLoop () noexcept
        {
#ifdef JOIN_HAS_IO_URING
            if constexpr (has_spin_v<IoPolicy>)
            {
                spinLoop ();
                return;
            }
#endif

            Backoff backoff;
            auto handler = [this] (auto&&... args) {
                this->dispatch (args...);
            };

            for (;;)
            {
                LoopPolicy<BasicIoLoop>::advance (_wheel);
                int count = readCommands ();

                count += _backend.poll (handler);

                if (JOIN_UNLIKELY (!_running.load (std::memory_order_acquire) && !_backend.pending ()))
                {
                    break;
                }

                if (count != 0)
                {
                    backoff.reset ();
                    continue;
                }

                if (!backoff.spinExhausted ())
                {
                    backoff ();
                    continue;
                }

                _wakeupState.store (WakeupState::Sleeping, std::memory_order_relaxed);
                std::atomic_thread_fence (std::memory_order_seq_cst);

                if (_commands.empty ())
                {
                    LoopPolicy<BasicIoLoop>::advance (_wheel);

                    timespec ts;
                    _backend.wait (LoopPolicy<BasicIoLoop>::timeout (_wheel, ts), handler);
                }

                backoff.reset ();
                _wakeupState.store (WakeupState::Spinning, std::memory_order_relaxed);
            }
        }

#ifdef JOIN_HAS_IO_URING
        /**
         * @brief busy polling event loop running in the event loop thread.
         */
        void spinLoop () noexcept
        {
            Backoff backoff (std::chrono::nanoseconds (spin_ns_v<IoPolicy>),
                             std::chrono::nanoseconds (yield_ns_v<IoPolicy>),
                             std::chrono::nanoseconds (sleep_ns_v<IoPolicy>));
            auto handler = [this] (auto&&... args) {
                this->dispatch (args...);
            };

            for (;;)
            {
                LoopPolicy<BasicIoLoop>::advance (_wheel);
                int count = readCommands ();

                count += _backend.poll (handler);

                if (JOIN_UNLIKELY (!_running.load (std::memory_order_acquire) && !_backend.pending ()))
                {
                    break;
                }

                if (count == 0)
                {
                    backoff ();
                }
                else
                {
                    backoff.reset ();
                }
            }
        }
#endif

        /// timer wheel advanced by the event loop, built first so that nothing leaks if it throws.
        Wheel _wheel{*this};

        /// I/O backend.
        Backend _backend;

        /// command queue.
        LocalMem::Mpsc::Queue<Command> _commands;

        /// event loop thread ID.
        std::atomic<pid_t> _threadId{Thread::invalidId};

        /// running flag.
        std::atomic<bool> _running{false};

        /// event loop wake up state.
        alignas (64) std::atomic<WakeupState> _wakeupState{WakeupState::Spinning};

        /// friendship with timer wheel run policy.
        friend class LoopPolicy<BasicIoLoop>;
    };
}

#endif
