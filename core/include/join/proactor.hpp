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

#ifndef JOIN_CORE_PROACTOR_HPP
#define JOIN_CORE_PROACTOR_HPP

// libjoin.
#include <join/slab_allocator.hpp>
#include <join/io_descriptor.hpp>
#include <join/io_operation.hpp>
#include <join/function.hpp>
#ifdef JOIN_HAS_IO_URING
#include <join/io_fixed_buffer.hpp>
#include <join/io_policy.hpp>
#include <join/wheel.hpp>
#else
#include <join/reactor.hpp>
#endif
#include <join/backoff.hpp>
#include <join/thread.hpp>
#include <join/memory.hpp>
#include <join/clock.hpp>
#include <join/queue.hpp>

// C++.
#include <initializer_list>
#include <unordered_map>
#include <type_traits>
#include <chrono>
#include <vector>

// C.
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <cerrno>

namespace join
{
    class CompletionHandler;
#ifdef JOIN_HAS_IO_URING
    template <typename IoPolicy>
    class BasicProactor;
    template <typename IoPolicy>
    class BasicProactorThread;

    template <typename IoPolicy>
    inline constexpr bool has_fixed_buffer_v<BasicProactor<IoPolicy>> = has_fixed_buffer_v<IoPolicy>;

    using Proactor = BasicProactor<IoDefaultPolicy>;
    using HybridProactor = BasicProactor<IoHybridPolicy>;
    using SqpollProactor = BasicProactor<IoSqpollPolicy>;
    using ProactorThread = BasicProactorThread<IoDefaultPolicy>;
    using HybridProactorThread = BasicProactorThread<IoHybridPolicy>;
    using SqpollProactorThread = BasicProactorThread<IoSqpollPolicy>;
#else
    class BasicProactor;
    class BasicProactorThread;

    template <typename T>
    inline constexpr bool has_fixed_buffer_v = false;

    using Proactor = BasicProactor;
    using ProactorThread = BasicProactorThread;
#endif
}

/**
 * @brief completion handler interface class.
 */
class join::CompletionHandler
{
    /// friendship with proactor.
#ifdef JOIN_HAS_IO_URING
    template <typename IoPolicy>
    friend class join::BasicProactor;
#else
    friend class join::BasicProactor;
#endif

public:
    /**
     * @brief create instance.
     */
    CompletionHandler () = default;

    /**
     * @brief copy constructor.
     * @param other other object to copy.
     */
    CompletionHandler (const CompletionHandler& other) = default;

    /**
     * @brief copy assignment operator.
     * @param other other object to copy.
     * @return current object.
     */
    CompletionHandler& operator= (const CompletionHandler& other) = default;

    /**
     * @brief move constructor.
     * @param other other object to move.
     */
    CompletionHandler (CompletionHandler&& other) = default;

    /**
     * @brief move assignment operator.
     * @param other other object to move.
     * @return current object.
     */
    CompletionHandler& operator= (CompletionHandler&& other) = default;

    /**
     * @brief destroy instance.
     */
    virtual ~CompletionHandler () = default;

protected:
    /**
     * @brief method called when an operation completes successfully.
     * @param op completed operation, left idle when a multishot ended and can be resubmitted.
     * @param result number of bytes transferred, operation-specific value, or negative errno on failure.
     */
    virtual void onComplete ([[maybe_unused]] IoOperation& op, [[maybe_unused]] int result)
    {
        // do nothing.
    }

    /**
     * @brief method called when an operation is cancelled.
     * @param op cancelled operation.
     * @param result -ECANCELED, or other negative errno on failure.
     */
    virtual void onCancel ([[maybe_unused]] IoOperation& op, [[maybe_unused]] int result)
    {
        // do nothing.
    }
};

/**
 * @brief basic proactor class.
 */
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy = join::IoDefaultPolicy>
class join::BasicProactor
#else
class join::BasicProactor : public join::EventHandler
#endif
{
private:
    /// command queue size.
    static constexpr size_t _queueSize = 1024;

#ifdef JOIN_HAS_IO_URING
    /**
     * @brief timer wheel run policy, letting the event loop advance the wheel.
     */
    class WheelPolicy
    {
    public:
        /**
         * @brief create instance.
         * @param proactor proactor advancing the wheel.
         */
        explicit WheelPolicy (BasicProactor& proactor) noexcept
        : _proactor (proactor)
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
         * @brief check if the calling thread is the proactor thread.
         * @return true if called from the proactor thread.
         */
        bool isRunnerThread () const noexcept
        {
            return _proactor.isProactorThread ();
        }

        /**
         * @brief wake the event loop up without waiting for it, so that it advances the wheel.
         * @param wheel wheel to advance.
         * @return 0 on success, -1 if the event loop is not running.
         */
        template <class Wheel>
        int flush ([[maybe_unused]] Wheel& wheel) noexcept
        {
            if (JOIN_UNLIKELY (!_proactor.isRunning ()))
            {
                return -1;
            }

            return _proactor.wakeup ();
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
         * @brief get the io_uring wait timeout, to be called by the event loop.
         * @param wheel wheel to check.
         * @param ts storage for the timeout.
         * @return ts filled with the time until the wheel has work, nullptr if no timer is armed.
         */
        template <class Wheel>
        static __kernel_timespec* timeout (const Wheel& wheel, __kernel_timespec& ts) noexcept
        {
            const std::chrono::nanoseconds next = wheel.next ();

            if (next == std::chrono::nanoseconds::max ())
            {
                return nullptr;
            }

            ts.tv_sec = next.count () / 1'000'000'000;
            ts.tv_nsec = next.count () % 1'000'000'000;

            return &ts;
        }

        /// proactor advancing the wheel.
        BasicProactor& _proactor;

        /// friendship with proactor.
        friend class BasicProactor;
    };
#endif

public:
    /// function invoked on the proactor thread.
    using InvokeHandler = Function<void (), 64>;

    /// deadline of an operation.
    using TimePoint = std::chrono::steady_clock::time_point;

#ifdef JOIN_HAS_IO_URING
    static_assert (sleep_ns_v<IoPolicy> == 0 || tick_ns_v<IoPolicy> >= sleep_ns_v<IoPolicy>,
                   "tick must not be finer than the backoff sleep");

    /// timer wheel, able to arm a timer for every queued command.
    using Wheel = BasicWheel<Monotonic, WheelPolicy, _queueSize, tick_ns_v<IoPolicy>>;

    /// registered I/O buffers.
    using FixedBuffer =
        std::conditional_t<has_fixed_buffer_v<IoPolicy>,
                           IoFixedBuffer<fixed_buffer_count_v<IoPolicy>, fixed_buffer_size_v<IoPolicy>>, NoFixedBuffer>;
#else
    /// timer wheel of the underlying reactor.
    using Wheel = Reactor::Wheel;
#endif

    /**
     * @brief initialize the proactor and its I/O backend.
     * @throw std::system_error on initialization failure.
     */
    explicit BasicProactor ();

    /**
     * @brief copy constructor.
     * @param other other object to copy.
     */
    BasicProactor (const BasicProactor& other) = delete;

    /**
     * @brief copy assignment operator.
     * @param other other object to copy.
     * @return current object.
     */
    BasicProactor& operator= (const BasicProactor& other) = delete;

    /**
     * @brief move constructor.
     * @param other other object to move.
     */
    BasicProactor (BasicProactor&& other) = delete;

    /**
     * @brief move assignment operator.
     * @param other other object to move.
     * @return current object.
     */
    BasicProactor& operator= (BasicProactor&& other) = delete;

    /**
     * @brief destroy instance.
     */
    ~BasicProactor () noexcept;

    /**
     * @brief submit an asynchronous operation to the proactor.
     * @param op operation to submit.
     * @param flush call io_uring_submit after pushing the SQE if true (io_uring only).
     * @param sync wait for submission acknowledgment if true (default: false).
     * @return 0 on success, -1 on failure.
     */
    int submit (IoOperation& op, bool flush = false, bool sync = false) noexcept;

    /**
     * @brief submit an asynchronous operation, cancelled after the given duration.
     * @param op operation to submit.
     * @param timeout maximum time granted to the operation.
     * @param flush call io_uring_submit after pushing the SQE if true (io_uring only).
     * @param sync wait for submission acknowledgment if true (default: false).
     * @return 0 on success, -1 on failure.
     */
    int submit (IoOperation& op, std::chrono::nanoseconds timeout, bool flush = false, bool sync = false) noexcept;

    /**
     * @brief submit an asynchronous operation, cancelled at the given time point.
     * @param op operation to submit.
     * @param deadline time point at which to give up, max to wait indefinitely.
     * @param flush call io_uring_submit after pushing the SQE if true (io_uring only).
     * @param sync wait for submission acknowledgment if true (default: false).
     * @return 0 on success, -1 on failure.
     */
    int submit (IoOperation& op, TimePoint deadline, bool flush = false, bool sync = false) noexcept;

    /**
     * @brief cancel an in-flight operation.
     * @param op operation to cancel.
     * @param flush call io_uring_submit after pushing the cancel SQE if true (io_uring only).
     * @param sync wait for cancellation acknowledgment if true (default: false).
     * @return 0 on success, -1 on failure (lastError set).
     */
    int cancel (IoOperation& op, bool flush = false, bool sync = false) noexcept;

    /**
     * @brief invoke a function from the proactor thread.
     * @param fn function to invoke, shall remain valid until invoked.
     * @param sync wait for operation completion if true.
     * @return 0 on success, -1 on failure.
     */
    int invoke (InvokeHandler* fn, bool sync = true) noexcept;

#ifdef JOIN_HAS_IO_URING
    /**
     * @brief flush pending submissions to the kernel.
     * @param sync wait for flush acknowledgment if true (default: false).
     * @return 0 on success, -1 on failure (lastError set).
     */
    int flush (bool sync = false) noexcept;
#endif

    /**
     * @brief suspend an I/O operation.
     * @param op operation to suspend.
     */
    void suspend (IoOperation& op) noexcept;

    /**
     * @brief resume an I/O operation.
     * @param op operation to resume.
     * @param handler new completion handler owning the operation.
     */
    void resume (IoOperation& op, CompletionHandler& handler) noexcept;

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

    /**
     * @brief register a provided buffer ring.
     * @param group buffer group id.
     * @param arena arena owning the buffers, reserved until the ring is unregistered, must outlive the proactor.
     * @return 0 on success, -1 on failure.
     * @throw std::system_error if the descriptor ring cannot be mapped.
     */
    template <size_t Count, size_t Size>
    int registerBufferRing (uint16_t group, LocalMem::SlabAllocator<Count, Size>& arena);

    /**
     * @brief register a provided buffer ring under the lowest free group id.
     * @param arena arena owning the buffers, reserved until the ring is unregistered, must outlive the proactor.
     * @return group id on success, -1 on failure.
     * @throw std::system_error if the descriptor ring cannot be mapped.
     */
    template <size_t Count, size_t Size>
    int registerBufferRing (LocalMem::SlabAllocator<Count, Size>& arena);

    /**
     * @brief unregister a provided buffer ring.
     * @param group buffer group id.
     * @return 0 on success, -1 on failure.
     */
    int unregisterBufferRing (uint16_t group);

#ifdef JOIN_HAS_NUMA
    /**
     * @brief bind proactor command queue and timer wheel memory to a NUMA node.
     * @param numa NUMA node ID.
     * @return 0 on success, -1 on failure.
     */
    int mbind (int numa) const noexcept;
#endif

    /**
     * @brief lock proactor command queue and timer wheel memory in RAM.
     * @return 0 on success, -1 on failure.
     */
    int mlock () const noexcept;

    /**
     * @brief check if the event loop is running.
     * @return true if the event loop is running.
     */
    bool isRunning () const noexcept;

    /**
     * @brief check if the calling thread is the proactor thread.
     * @return true if called from the proactor thread.
     */
    bool isProactorThread () const noexcept;

    /**
     * @brief get the timer wheel advanced by the event loop.
     * @return timer wheel.
     */
    Wheel& wheel () noexcept;

#ifdef JOIN_HAS_IO_URING
    /**
     * @brief get the registered I/O buffers.
     * @return registered I/O buffers.
     */
    FixedBuffer& fixedBuffer () noexcept
        requires has_fixed_buffer_v<IoPolicy>;
#endif

private:
    /**
     * @brief event loop wakeup state.
     */
    enum class WakeupState
    {
        Sleeping, /**< the event loop is asleep or about to sleep, a wakeup write is required. */
        Waking,   /**< the event loop is asleep but an eventfd wakeup is already in flight. */
        Spinning, /**< the event loop is busy-polling and will pick up commands without a wakeup. */
    };

    /**
     * @brief command type for proactor dispatcher.
     */
    enum class CommandType
    {
        Submit, /**< submit an operation. */
        Cancel, /**< cancel an in-flight operation. */
        Invoke, /**< invoke a function. */
        Stop,   /**< stop the event loop. */
#ifdef JOIN_HAS_IO_URING
        Flush, /**< flush pending submissions to the kernel. */
#endif
    };

    /**
     * @brief command for proactor dispatcher.
     */
    struct alignas (64) Command
    {
        CommandType type;                       /**< command type. */
        IoOperation* op;                        /**< target operation, or nullptr for Stop/Flush. */
        bool flush;                             /**< if true, call io_uring_submit after processing (io_uring only). */
        std::atomic<bool>* done;                /**< set to true when the command is processed. */
        std::error_code* errc;                  /**< filled with the error code on failure. */
        InvokeHandler* fn;                      /**< function to invoke, or nullptr for other commands. */
        TimePoint deadline = TimePoint::max (); /**< deadline of the submitted operation. */
    };

    /**
     * @brief write command to queue and wake dispatcher.
     * @param cmd command to write.
     * @return 0 on success, -1 on failure.
     */
    int writeCommand (const Command& cmd) noexcept;

#ifdef JOIN_HAS_IO_URING
    /**
     * @brief wake the event loop up if it is asleep.
     * @return 0 on success, -1 on failure.
     */
    int wakeup () noexcept;
#endif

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
     * @brief submit an operation directly to the backend.
     * @param op operation to submit.
     * @param flush if true, flush pending submissions to the kernel after submitting (io_uring only).
     * @param deadline time point at which to give up, max to wait indefinitely.
     * @return 0 on success, -1 on failure.
     */
    int submitOperation (IoOperation& op, bool flush, TimePoint deadline = TimePoint::max ()) noexcept;

    /**
     * @brief arm the timer of an operation.
     * @param op operation to arm.
     * @param deadline time point at which to give up.
     * @return 0 on success, -1 on failure.
     */
    int armOperation (IoOperation& op, TimePoint deadline) noexcept;

    /**
     * @brief disarm the timer of an operation.
     * @param op operation to disarm.
     */
    void disarmOperation (IoOperation& op) noexcept;

    /**
     * @brief expire an operation.
     * @param op operation to expire.
     */
    void expireOperation (IoOperation& op) noexcept;

    /**
     * @brief cancel an in-flight operation directly in the backend.
     * @param op operation to cancel.
     * @param flush if true, flush pending submissions to the kernel after cancelling (io_uring only).
     * @return 0 on success, -1 on failure.
     */
    int cancelOperation (IoOperation& op, bool flush) noexcept;

    /**
     * @brief cancel all in-flight operations.
     * @param flush submit the cancellations if true.
     */
    void cancelAllOperations (bool flush) noexcept;

    /**
     * @brief invoke function.
     * @param fn function to invoke.
     * @return 0 on success, -1 on failure.
     */
    int invokeFunction (InvokeHandler* fn) noexcept;

    /**
     * @brief invoke completion callback.
     * @param op operation to dispatch.
     * @param result negative errno or bytes-transferred result.
     * @param cancelled if true, dispatch to onCancel; otherwise to onComplete.
     */
    void notifyOperation (IoOperation& op, int result, bool cancelled) noexcept;

    /**
     * @brief dispatch completion callback and reset operation state.
     * @param op operation to dispatch.
     * @param result negative errno or bytes-transferred result.
     * @param cancelled if true, dispatch to onCancel; otherwise to onComplete.
     */
    void dispatchOperation (IoOperation& op, int result, bool cancelled) noexcept;

    /**
     * @brief end an operation, dispatching onCancel or onComplete.
     * @param op operation to end.
     * @param result negative errno or bytes-transferred result.
     * @param cancelled if true, dispatch to onCancel; otherwise to onComplete.
     */
    void endOperation (IoOperation& op, int result, bool cancelled = false) noexcept;

    /**
     * @brief reset an operation that could not be submitted.
     * @param op operation to reset.
     */
    void resetOperation (IoOperation& op) noexcept;

#ifdef JOIN_HAS_IO_URING
    /**
     * @brief get a free submission queue entry, submitting pending entries if the ring is full.
     * @return pointer to sqe, or nullptr if unavailable.
     */
    io_uring_sqe* getSqe () noexcept;

    /**
     * @brief prepare a submission queue entry for the given operation and attach it as user data.
     * @param sqe submission queue entry.
     * @param op operation to prepare.
     */
    void prepareSqe (io_uring_sqe* sqe, IoOperation& op) noexcept;

    /**
     * @brief dispatch a completion queue entry to the appropriate handler.
     * @param cqe completion queue entry.
     */
    void dispatchCqe (io_uring_cqe* cqe) noexcept;

    /**
     * @brief run the backend event loop until stop() is called.
     */
    void eventLoop () noexcept;

    /**
     * @brief run the default io_uring event loop (blocking wait with eventfd wakeup) until stop() is called.
     */
    void eventLoop (std::false_type, std::false_type) noexcept;

    /**
     * @brief run the hybrid backend event loop until stop() is called.
     */
    void eventLoop (std::true_type, std::false_type) noexcept;

    /**
     * @brief run the sqpoll backend event loop until stop() is called.
     */
    void eventLoop (std::true_type, std::true_type) noexcept;
#else
    /**
     * @brief method called when events are reported on handle.
     * @param fd file descriptor.
     * @param revents events reported by the reactor.
     */
    void onEvent (int fd, uint32_t revents) noexcept override;

    /**
     * @brief notify every poll operation of a queue whose descriptor is ready and execute its first other operation.
     * @param descriptor ready descriptor.
     * @param write true to serve the write queue, false to serve the read queue.
     * @param revents events reported by the reactor.
     */
    void processQueue (IoDescriptor& descriptor, bool write, uint32_t revents) noexcept;

    /**
     * @brief execute an operation whose descriptor is ready.
     * @param op operation to execute.
     * @param revents events reported by the reactor.
     */
    void processOperation (IoOperation& op, uint32_t revents) noexcept;

    /**
     * @brief execute the syscall described by op.
     * @param op operation to execute.
     * @param revents events reported by the reactor.
     * @return bytes transferred or ready events (>= 0), or -errno (< 0).
     */
    static int executeOperation (IoOperation& op, uint32_t revents) noexcept;
#endif

#ifdef JOIN_HAS_IO_URING
    /// timer wheel advanced by the event loop, built first so that nothing leaks if it throws.
    Wheel _wheel{*this};

    /// registered I/O buffers.
    [[no_unique_address]] FixedBuffer _fixedBuffer;
#endif

    /// command queue.
    LocalMem::Mpsc::Queue<Command> _commands;

    /// event loop wakeup state.
#ifdef JOIN_HAS_IO_URING
    alignas (64) std::atomic<WakeupState> _wakeupState{WakeupState::Spinning};
#else
    alignas (64) std::atomic<WakeupState> _wakeupState{WakeupState::Sleeping};
#endif

    /// eventfd descriptor.
    IoDescriptor _wakeup;

#ifdef JOIN_HAS_IO_URING
    /// buffer for the wakeup eventfd read.
    alignas (64) uint64_t _wakeupBuf = 0;

    /// internal operation used to watch the wakeup eventfd.
    IoOperation _wakeupOp = {};

    /// io_uring instance.
    io_uring _ring = {};

    /// in-flight operations.
    std::vector<IoOperation*> _pendingOps;

    /// proactor thread id.
    std::atomic<pid_t> _threadId{Thread::invalidId};

    /// running flag.
    std::atomic<bool> _running{false};
#else
    /// descriptors with pending operations.
    IoDescriptor* _descriptors = nullptr;

    /// descriptor being dispatched.
    IoDescriptor* _dispatching = nullptr;

    /// stop requested.
    bool _stopping = false;

    /// reactor instance.
    Reactor _reactor;
#endif

    /// registered provided buffer rings.
    std::unordered_map<uint16_t, IoRingBuffer> _bufferRings;

#ifndef JOIN_HAS_IO_URING
    /// friendship with descriptor.
    friend class join::IoDescriptor;
#endif
};

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : submit
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
int join::BasicProactor<IoPolicy>::submit (IoOperation& op, bool flush, bool sync) noexcept
#else
inline int join::BasicProactor::submit (IoOperation& op, bool flush, bool sync) noexcept
#endif
{
    return submit (op, TimePoint::max (), flush, sync);
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : submit
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
int join::BasicProactor<IoPolicy>::submit (IoOperation& op, std::chrono::nanoseconds timeout, bool flush,
                                           bool sync) noexcept
#else
inline int join::BasicProactor::submit (IoOperation& op, std::chrono::nanoseconds timeout, bool flush,
                                        bool sync) noexcept
#endif
{
    return submit (op, std::chrono::steady_clock::now () + timeout, flush, sync);
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : submit
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
int join::BasicProactor<IoPolicy>::submit (IoOperation& op, TimePoint deadline, bool flush, bool sync) noexcept
#else
inline int join::BasicProactor::submit (IoOperation& op, TimePoint deadline, bool flush, bool sync) noexcept
#endif
{
    if (isProactorThread ())
    {
        return submitOperation (op, flush, deadline);
    }

    std::atomic<bool> done{false}, *pdone = nullptr;
    std::error_code errc, *perrc = nullptr;

    if (JOIN_UNLIKELY (sync))
    {
        pdone = &done;
        perrc = &errc;
    }

    if (JOIN_UNLIKELY (writeCommand ({CommandType::Submit, &op, flush, pdone, perrc, nullptr, deadline}) == -1))
    {
        return -1;  // LCOV_EXCL_LINE
    }

    if (JOIN_UNLIKELY (sync))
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

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : cancel
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
int join::BasicProactor<IoPolicy>::cancel (IoOperation& op, bool flush, bool sync) noexcept
#else
inline int join::BasicProactor::cancel (IoOperation& op, bool flush, bool sync) noexcept
#endif
{
    if (isProactorThread ())
    {
        return cancelOperation (op, flush);
    }

    std::atomic<bool> done{false}, *pdone = nullptr;
    std::error_code errc, *perrc = nullptr;

    if (JOIN_UNLIKELY (sync))
    {
        pdone = &done;
        perrc = &errc;
    }

    if (JOIN_UNLIKELY (writeCommand ({CommandType::Cancel, &op, flush, pdone, perrc, nullptr}) == -1))
    {
        return -1;  // LCOV_EXCL_LINE
    }

    if (JOIN_UNLIKELY (sync))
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

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : invoke
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
int join::BasicProactor<IoPolicy>::invoke (InvokeHandler* fn, bool sync) noexcept
#else
inline int join::BasicProactor::invoke (InvokeHandler* fn, bool sync) noexcept
#endif
{
    if (isProactorThread ())
    {
        return invokeFunction (fn);
    }

    std::atomic<bool> done{false}, *pdone = nullptr;
    std::error_code errc, *perrc = nullptr;

    if (JOIN_LIKELY (sync))
    {
        pdone = &done;
        perrc = &errc;
    }

    if (JOIN_UNLIKELY (writeCommand ({CommandType::Invoke, nullptr, false, pdone, perrc, fn}) == -1))
    {
        return -1;  // LCOV_EXCL_LINE
    }

    if (JOIN_LIKELY (sync))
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

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : suspend
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
void join::BasicProactor<IoPolicy>::suspend (IoOperation& op) noexcept
#else
inline void join::BasicProactor::suspend (IoOperation& op) noexcept
#endif
{
    Backoff backoff;
    for (;;)
    {
        IoOperation::State expected = op.state.load (std::memory_order_acquire);
        if ((expected == IoOperation::State::Idle) || (expected == IoOperation::State::Submitted))
        {
            if (op.state.compare_exchange_strong (expected, IoOperation::State::Suspended, std::memory_order_acquire,
                                                  std::memory_order_relaxed))
            {
                op.resume = expected;
                return;
            }
        }
        else if ((expected == IoOperation::State::Busy) && isProactorThread ())
        {
            return;
        }

        backoff ();
    }
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : resume
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
void join::BasicProactor<IoPolicy>::resume (IoOperation& op, CompletionHandler& handler) noexcept
#else
inline void join::BasicProactor::resume (IoOperation& op, CompletionHandler& handler) noexcept
#endif
{
    op.handler = &handler;
    IoOperation::State expected = IoOperation::State::Suspended;
    op.state.compare_exchange_strong (expected, op.resume, std::memory_order_release, std::memory_order_relaxed);
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : invokeFunction
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
int join::BasicProactor<IoPolicy>::invokeFunction (InvokeHandler* fn) noexcept
#else
inline int join::BasicProactor::invokeFunction (InvokeHandler* fn) noexcept
#endif
{
    if (JOIN_UNLIKELY ((fn == nullptr) || !*fn))
    {
        lastError = make_error_code (Errc::InvalidParam);
        return -1;
    }

    (*fn) ();

    return 0;
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : armOperation
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
int join::BasicProactor<IoPolicy>::armOperation (IoOperation& op, TimePoint deadline) noexcept
#else
inline int join::BasicProactor::armOperation (IoOperation& op, TimePoint deadline) noexcept
#endif
{
    if (JOIN_UNLIKELY (op.multishot || op.linked))
    {
        lastError = make_error_code (Errc::InvalidParam);
        return -1;
    }

    ssize_t timer = wheel ().setOneShot (Monotonic::TimePoint (deadline.time_since_epoch ()), [this, &op] () {
        expireOperation (op);
    });
    if (JOIN_UNLIKELY (timer == -1))
    {
        return -1;
    }

    op.timer = timer;

    return 0;
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : disarmOperation
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
void join::BasicProactor<IoPolicy>::disarmOperation (IoOperation& op) noexcept
#else
inline void join::BasicProactor::disarmOperation (IoOperation& op) noexcept
#endif
{
    if (op.timer > 0)
    {
        wheel ().cancel (op.timer);
    }

    op.timer = 0;
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : notifyOperation
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
void join::BasicProactor<IoPolicy>::notifyOperation (IoOperation& op, int result, bool cancelled) noexcept
#else
inline void join::BasicProactor::notifyOperation (IoOperation& op, int result, bool cancelled) noexcept
#endif
{
    if (JOIN_LIKELY (op.handler))
    {
        if (cancelled)
        {
            op.handler->onCancel (op, result);
        }
        else
        {
            op.handler->onComplete (op, result);
        }
    }
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : dispatchOperation
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
void join::BasicProactor<IoPolicy>::dispatchOperation (IoOperation& op, int result, bool cancelled) noexcept
#else
inline void join::BasicProactor::dispatchOperation (IoOperation& op, int result, bool cancelled) noexcept
#endif
{
    Backoff backoff;
    for (;;)
    {
        IoOperation::State expected = op.state.load (std::memory_order_relaxed);
        if (expected != IoOperation::State::Suspended)
        {
            if (op.state.compare_exchange_strong (expected, IoOperation::State::Busy, std::memory_order_acquire,
                                                  std::memory_order_relaxed))
            {
                break;
            }
        }
        backoff ();  // LCOV_EXCL_LINE
    }

    if (JOIN_UNLIKELY (op.multishot))
    {
        if ((op.code == static_cast<uint8_t> (IoOperation::Opcode::RecvMsg)) && (op.data.msg.ring != nullptr))
        {
            op.data.msg.ring->unbind ();
            op.data.msg.ring = nullptr;
        }
        else if ((op.code == static_cast<uint8_t> (IoOperation::Opcode::Recv)) && (op.data.stream.ring != nullptr))
        {
            op.data.stream.ring->unbind ();
            op.data.stream.ring = nullptr;
        }
    }

    op.more = false;

    if (JOIN_UNLIKELY (op.timer != 0))
    {
        if ((op.timer < 0) && cancelled)
        {
            result = -ETIMEDOUT;
        }

        disarmOperation (op);
    }

    notifyOperation (op, result, cancelled);
}

// =========================================================================
//   CLASS     : BasicProactor
//   METHOD    : resetOperation
// =========================================================================
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy>
void join::BasicProactor<IoPolicy>::resetOperation (IoOperation& op) noexcept
#else
inline void join::BasicProactor::resetOperation (IoOperation& op) noexcept
#endif
{
    disarmOperation (op);

    IoOperation::State expected = IoOperation::State::Submitted;
    if (!op.state.compare_exchange_strong (expected, IoOperation::State::Idle, std::memory_order_release,
                                           std::memory_order_relaxed) &&
        (expected != IoOperation::State::Busy))  // LCOV_EXCL_LINE
    {
        op.resume = IoOperation::State::Idle;  // LCOV_EXCL_LINE
    }
}

#ifdef JOIN_HAS_IO_URING
#include "proactor_uring.hpp"
#else
#include "proactor_epoll.hpp"
#endif

/**
 * @brief Convenience class that owns a Proactor running on a dedicated background thread.
 */
#ifdef JOIN_HAS_IO_URING
template <typename IoPolicy = join::IoDefaultPolicy>
class join::BasicProactorThread
#else
class join::BasicProactorThread
#endif
{
public:
    /**
     * @brief get the Proactor instance owned by the singleton ProactorThread.
     * @return reference to the Proactor.
     */
#ifdef JOIN_HAS_IO_URING
    static BasicProactor<IoPolicy>& proactor ()
#else
    static BasicProactor& proactor ()
#endif
    {
        return instance ()._proactor;
    }

    /**
     * @brief set proactor thread affinity.
     * @param core CPU core (-1 to disable pinning).
     * @return 0 on success, -1 on failure.
     */
    static int affinity (int core)
    {
        return instance ()._dispatcher.affinity (core);
    }

    /**
     * @brief get proactor thread affinity.
     * @return core index, or -1 if not pinned.
     */
    static int affinity () noexcept
    {
        return instance ()._dispatcher.affinity ();
    }

    /**
     * @brief set proactor thread scheduling priority.
     * @param prio 0 = SCHED_OTHER, 1-99 = SCHED_FIFO.
     * @return 0 on success, -1 on failure.
     */
    static int priority (int prio)
    {
        return instance ()._dispatcher.priority (prio);
    }

    /**
     * @brief get proactor thread scheduling priority.
     * @return current priority.
     */
    static int priority () noexcept
    {
        return instance ()._dispatcher.priority ();
    }

    /**
     * @brief get the native handle of the proactor thread.
     * @return pthread_t handle.
     */
    static pthread_t handle () noexcept
    {
        return instance ()._dispatcher.handle ();
    }

#ifdef JOIN_HAS_NUMA
    /**
     * @brief bind proactor command queue and timer wheel memory to a NUMA node.
     * @param numa NUMA node ID.
     * @return 0 on success, -1 on failure.
     */
    static int mbind (int numa) noexcept
    {
        return instance ()._proactor.mbind (numa);
    }
#endif

    /**
     * @brief lock proactor command queue and timer wheel memory in RAM.
     * @return 0 on success, -1 on failure.
     */
    static int mlock () noexcept
    {
        return instance ()._proactor.mlock ();
    }

private:
    /**
     * @brief get the singleton ProactorThread instance.
     * @return reference to the singleton ProactorThread.
     */
    static BasicProactorThread& instance ()
    {
        static BasicProactorThread proactorThread;
        return proactorThread;
    }

    /**
     * @brief construct the ProactorThread and start the event loop thread.
     */
    BasicProactorThread ()
    {
        _dispatcher = Thread ([this] () {
            _proactor.run ();
        });

        Backoff backoff;
        while (!_proactor.isRunning ())
        {
            backoff ();
        }
    }

    /**
     * @brief copy constructor.
     * @param other other object to copy.
     */
    BasicProactorThread (const BasicProactorThread&) = delete;

    /**
     * @brief copy assignment operator.
     * @param other other object to copy.
     * @return current object.
     */
    BasicProactorThread& operator= (const BasicProactorThread&) = delete;

    /**
     * @brief move constructor.
     * @param other other object to move.
     */
    BasicProactorThread (BasicProactorThread&&) = delete;

    /**
     * @brief move assignment operator.
     * @param other other object to move.
     * @return current object.
     */
    BasicProactorThread& operator= (BasicProactorThread&&) = delete;

    /**
     * @brief destroy the ProactorThread and cleanly shut down the event loop.
     */
    ~BasicProactorThread ()
    {
        _proactor.stop ();
        _dispatcher.join ();
    }

#ifdef JOIN_HAS_IO_URING
    /// owned Proactor instance.
    BasicProactor<IoPolicy> _proactor;
#else
    /// owned Proactor instance.
    BasicProactor _proactor;
#endif

    /// background dispatcher thread.
    Thread _dispatcher;
};

#endif
