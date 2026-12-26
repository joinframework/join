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

#ifndef JOIN_CORE_ASYNC_SOCKET_HPP
#define JOIN_CORE_ASYNC_SOCKET_HPP

// libjoin.
#include <join/async_operation.hpp>
#include <join/io_descriptor.hpp>
#include <join/proactor.hpp>
#include <join/protocol.hpp>
#include <join/backoff.hpp>
#include <join/memory.hpp>
#include <join/socket.hpp>
#include <join/utils.hpp>

// C++.
#include <system_error>
#include <utility>
#include <atomic>
#include <chrono>
#include <memory>
#include <array>
#include <new>

// C.
#include <sys/socket.h>
#include <poll.h>

namespace join
{
    /**
     * @brief zero-copy send support.
     */
    template <class Protocol>
    inline constexpr bool has_zero_copy_v = false;

    /**
     * @brief zero-copy send support of TCP.
     */
    template <>
    inline constexpr bool has_zero_copy_v<Tcp> = true;

    /**
     * @brief zero-copy send support of UDP.
     */
    template <>
    inline constexpr bool has_zero_copy_v<Udp> = true;

    /**
     * @brief basic asynchronous socket class.
     */
    template <class Protocol, class ProactorType, class Allocator>
    class BasicAsyncSocket : public CompletionHandler
    {
    public:
        using Socket = typename Protocol::Socket;
        using Endpoint = typename Protocol::Endpoint;
        using TimePoint = typename ProactorType::TimePoint;
        using AsyncWait = BasicAsyncWait<Protocol, ProactorType>;
        using WaitHandler = typename AsyncWait::Wait;

        /// number of allocator slots.
        static constexpr size_t _slotCount = Allocator::count;

        /// number of operations in flight.
        static constexpr size_t _opCount = _slotCount - 1;

        static_assert (_opCount > 0, "a socket needs at least one operation slot");
        static_assert (Allocator::pools == 1, "the operations allocator needs a single pool");
        static_assert (AsyncSocketOp<Protocol, ProactorType>::maxSize <= Allocator::size,
                       "operation larger than an allocator slot");

    protected:
        /**
         * @brief create the socket instance.
         * @param proactor proactor driving the operations.
         * @throw std::system_error if mmap fails.
         * @throw std::bad_alloc if the allocator cannot be created.
         */
        explicit BasicAsyncSocket (ProactorType& proactor = ProactorThread::proactor ())
        : _proactor (&proactor)
        , _allocator (new Allocator ())
        , _owner (true)
        {
        }

        /**
         * @brief create the socket instance adopting an already opened socket.
         * @param sock socket to adopt.
         * @param proactor proactor driving the operations.
         * @throw std::system_error if mmap fails.
         * @throw std::bad_alloc if the allocator cannot be created.
         */
        explicit BasicAsyncSocket (Socket&& sock, ProactorType& proactor = ProactorThread::proactor ())
        : _proactor (&proactor)
        , _socket (std::move (sock))
        , _allocator (new Allocator ())
        , _owner (true)
        {
        }

        /**
         * @brief create instance with a caller allocator.
         * @param allocator caller allocator.
         * @param proactor proactor driving the operations.
         */
        explicit BasicAsyncSocket (Allocator& allocator, ProactorType& proactor = ProactorThread::proactor ())
        : _proactor (&proactor)
        , _allocator (std::addressof (allocator))
        {
        }

        /**
         * @brief adopt a socket with a caller allocator.
         * @param sock socket to adopt.
         * @param allocator caller allocator.
         * @param proactor proactor driving the operations.
         */
        BasicAsyncSocket (Socket&& sock, Allocator& allocator, ProactorType& proactor = ProactorThread::proactor ())
        : _proactor (&proactor)
        , _socket (std::move (sock))
        , _allocator (std::addressof (allocator))
        {
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        BasicAsyncSocket (const BasicAsyncSocket& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        BasicAsyncSocket (BasicAsyncSocket&& other) noexcept
        : _proactor (other._proactor)
        {
            other.suspendAll ();

            _descriptor = std::exchange (other._descriptor, nullptr);

            _allocator = other._allocator;
            _owner = std::exchange (other._owner, false);

            if (_owner)
            {
                other._allocator = nullptr;
            }

            for (size_t i = 0; i < other._ops.size (); ++i)
            {
                _ops[i].store (other._ops[i].exchange (nullptr, std::memory_order_acq_rel), std::memory_order_release);
            }

            _socket = std::move (other._socket);
        }

    public:
        /**
         * @brief copy assignment operator.
         * @param other other object to assign.
         * @return assigned object.
         */
        BasicAsyncSocket& operator= (const BasicAsyncSocket& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to assign.
         * @return assigned object.
         */
        BasicAsyncSocket& operator= (BasicAsyncSocket&& other) noexcept
        {
            if (this == &other)
            {
                return *this;
            }

            close ();

            _proactor = other._proactor;

            other.suspendAll ();

            if (_descriptor != nullptr)
            {
                _descriptor->~IoDescriptor ();
                _allocator->deallocate (_descriptor);
            }

            _descriptor = std::exchange (other._descriptor, nullptr);

            if (_owner)
            {
                delete _allocator;
            }

            _allocator = other._allocator;
            _owner = std::exchange (other._owner, false);

            if (_owner)
            {
                other._allocator = nullptr;
            }

            for (size_t i = 0; i < other._ops.size (); ++i)
            {
                _ops[i].store (other._ops[i].exchange (nullptr, std::memory_order_acq_rel), std::memory_order_release);
            }

            _socket = std::move (other._socket);

            return *this;
        }

        /**
         * @brief destroy the socket instance.
         */
        virtual ~BasicAsyncSocket ()
        {
            close ();

            if (_descriptor != nullptr)
            {
                _descriptor->~IoDescriptor ();
                _allocator->deallocate (_descriptor);
            }

            if (_owner)
            {
                delete _allocator;
            }
        }

        /**
         * @brief open socket using the given protocol.
         * @param protocol protocol to use.
         * @return 0 on success, -1 on failure.
         */
        int open (const Protocol& protocol = Protocol ()) noexcept
        {
            return _socket.open (protocol);
        }

        /**
         * @brief close the socket, cancelling the operations in flight.
         */
        void close () noexcept
        {
            bool pending = false;
            typename ProactorType::InvokeHandler fn = [this, &pending] () {
                cancelAll ();
                pending = pendingAny ();
                return 0;
            };
            Backoff backoff;

            do
            {
                if (_proactor->isRunning ())
                {
                    _proactor->invoke (&fn);
                }
                else
                {
                    fn ();
                }

                backoff ();
            }
            while (!_proactor->isLoopThread () && pending);

            if (_descriptor != nullptr)
            {
                _proactor->detach (*_descriptor);
            }

            _socket.close ();

            if (_descriptor != nullptr)
            {
                _descriptor->handle (-1);
            }
        }

        /**
         * @brief register a provided buffer ring on the proactor driving this socket.
         * @param group buffer group id.
         * @param arena arena owning the buffers, reserved until the ring is unregistered, must outlive the proactor.
         * @return 0 on success, -1 on failure.
         * @throw std::system_error if the descriptor ring cannot be mapped.
         */
        template <size_t Count, size_t Size>
        int registerBufferRing (uint16_t group, LocalMem::SlabAllocator<Count, Size>& arena)
        {
            return _proactor->registerBufferRing (group, arena);
        }

        /**
         * @brief unregister a provided buffer ring from the proactor driving this socket.
         * @param group buffer group id.
         * @return 0 on success, -1 on failure.
         */
        int unregisterBufferRing (uint16_t group)
        {
            return _proactor->unregisterBufferRing (group);
        }

        /**
         * @brief start an asynchronous wait for the socket to become ready in one direction.
         * @param handler handler invoked on completion.
         * @param wantRead wait until the socket is readable.
         * @param wantWrite wait until the socket is writable.
         * @param flush flush the submission queue.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncWait (WaitHandler handler, bool wantRead, bool wantWrite, bool flush = true) noexcept
        {
            return asyncWait (std::move (handler), wantRead, wantWrite, TimePoint::max (), flush);
        }

        /**
         * @brief start an asynchronous wait in one direction, giving up after the given duration.
         * @param handler handler invoked on completion.
         * @param wantRead wait until the socket is readable.
         * @param wantWrite wait until the socket is writable.
         * @param timeout maximum time granted to the operation.
         * @param flush flush the submission queue.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncWait (WaitHandler handler, bool wantRead, bool wantWrite, std::chrono::nanoseconds timeout,
                           bool flush = true) noexcept
        {
            return asyncWait (std::move (handler), wantRead, wantWrite, std::chrono::steady_clock::now () + timeout,
                              flush);
        }

        /**
         * @brief start an asynchronous wait in one direction, giving up at the given time point.
         * @param handler handler invoked on completion.
         * @param wantRead wait until the socket is readable.
         * @param wantWrite wait until the socket is writable.
         * @param deadline time point at which to give up, max to wait indefinitely.
         * @param flush flush the submission queue.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncWait (WaitHandler handler, bool wantRead, bool wantWrite, TimePoint deadline,
                           bool flush = true) noexcept
        {
            if (JOIN_UNLIKELY (!_socket.opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            if (JOIN_UNLIKELY (wantRead == wantWrite))
            {
                lastError = make_error_code (Errc::InvalidParam);
                return -1;
            }

            AsyncWait* wait = allocateOperation<AsyncWait> ();
            if (JOIN_UNLIKELY (wait == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            wait->waitHandler = std::move (handler);
            wait->op = IoOperation::makePoll (descriptor (), wantRead ? POLLIN : POLLOUT, this);
            wait->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            size_t index = _allocator->getIndex (wait);

            if (_proactor->submit (wait->op, deadline, flush, false) == -1)
            {
                // LCOV_EXCL_START
                releaseOperation (wait);
                return -1;
                // LCOV_EXCL_STOP
            }

            return static_cast<ssize_t> (index);
        }

        /**
         * @brief start an asynchronous multishot wait, staying armed until cancelled or failed.
         * @param handler handler invoked on completion.
         * @param wantRead wait until the socket is readable.
         * @param wantWrite wait until the socket is writable.
         * @param flush flush the submission queue.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncWaitMulti (WaitHandler handler, bool wantRead, bool wantWrite, bool flush = true) noexcept
        {
            if (JOIN_UNLIKELY (!_socket.opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            if (JOIN_UNLIKELY (wantRead == wantWrite))
            {
                lastError = make_error_code (Errc::InvalidParam);
                return -1;
            }

            AsyncWait* wait = allocateOperation<AsyncWait> ();
            if (JOIN_UNLIKELY (wait == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            wait->waitHandler = std::move (handler);
            wait->op = IoOperation::makePollMulti (descriptor (), wantRead ? POLLIN : POLLOUT, this);
            wait->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            size_t index = _allocator->getIndex (wait);

            if (_proactor->submit (wait->op, flush, false) == -1)
            {
                // LCOV_EXCL_START
                releaseOperation (wait);
                return -1;
                // LCOV_EXCL_STOP
            }

            return static_cast<ssize_t> (index);
        }

        /**
         * @brief cancel the operation stored at the given index, if in flight.
         * @param index index of the operation to cancel.
         * @return 0 on success, -1 on failure.
         */
        int cancel (size_t index) noexcept
        {
            if (JOIN_UNLIKELY (index >= _ops.size ()))
            {
                lastError = make_error_code (Errc::InvalidParam);
                return -1;
            }

            IoOperation* op = _ops[index].load (std::memory_order_acquire);

            return (op != nullptr) ? cancelOperation (*op) : 0;
        }

#ifdef JOIN_HAS_IO_URING
        /**
         * @brief flush the pending submissions of the proactor driving this socket.
         * @return 0 on success, -1 on failure.
         */
        int flush () noexcept
        {
            return _proactor->flush (false);
        }
#endif

        /**
         * @brief determine the local endpoint associated with this socket.
         * @return local endpoint.
         */
        Endpoint localEndpoint () const noexcept
        {
            return _socket.localEndpoint ();
        }

        /**
         * @brief check if the socket is opened.
         * @return true if opened, false otherwise.
         */
        bool opened () const noexcept
        {
            return _socket.opened ();
        }

        /**
         * @brief get address family.
         * @return address family.
         */
        int family () const noexcept
        {
            return _socket.family ();
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        int type () const noexcept
        {
            return _socket.type ();
        }

        /**
         * @brief get socket protocol.
         * @return socket protocol.
         */
        int protocol () const noexcept
        {
            return _socket.protocol ();
        }

        /**
         * @brief get socket native handle.
         * @return socket native handle.
         */
        int handle () const noexcept
        {
            return _socket.handle ();
        }

    protected:
        /**
         * @brief method called when an operation completes.
         * @param op completed operation.
         * @param result number of bytes transferred, or negative errno.
         */
        void onComplete (IoOperation& op, int result) noexcept override
        {
            std::error_code code =
                (result < 0) ? std::error_code (-result, std::generic_category ()) : std::error_code ();

            dispatch (op, code, (result > 0) ? static_cast<size_t> (result) : 0);
        }

        /**
         * @brief method called when an operation is cancelled.
         * @param op cancelled operation.
         * @param result negative errno.
         */
        void onCancel (IoOperation& op, int result) noexcept override
        {
            dispatch (op, std::error_code (-result, std::generic_category ()), 0);
        }

        /**
         * @brief invoke the completion handler of the given operation, then release it.
         * @param op completed operation.
         * @param code error code reported by the kernel.
         * @param size number of bytes transferred, or ready events.
         */
        virtual void dispatch (IoOperation& op, const std::error_code& code, size_t size) noexcept
        {
            completeWait (reinterpret_cast<AsyncWait*> (&op), code, size);
        }

        /**
         * @brief invoke the wait completion handler.
         * @param wait completed wait operation.
         * @param code error code reported by the kernel.
         * @param revents ready events.
         */
        void completeWait (AsyncWait* wait, const std::error_code& code, size_t revents) noexcept
        {
            std::error_code result = code;

            if (!result)
            {
                bool ready = (revents & wait->op.data.poll.events) != 0;

                if (JOIN_UNLIKELY (revents & POLLERR))
                {
                    int err = 0;
                    socklen_t len = sizeof (err);
                    ::getsockopt (_socket.handle (), SOL_SOCKET, SO_ERROR, &err, &len);

                    if (JOIN_LIKELY (err != 0))
                    {
                        result = std::error_code (err, std::generic_category ());
                    }
                    else
                    {
                        result = make_error_code (Errc::OperationFailed);  // LCOV_EXCL_LINE
                    }
                }
                else if (JOIN_UNLIKELY ((revents & POLLHUP) && !ready))
                {
                    result = make_error_code (Errc::ConnectionClosed);
                }
            }

            if (wait->op.more && !result && !(revents & POLLHUP))
            {
                if (JOIN_LIKELY (wait->waitHandler))
                {
                    wait->waitHandler (result, true);
                }

                return;
            }

            if (wait->op.more)
            {
                if (!wait->ending)
                {
                    wait->ending = true;
                    wait->result = result;
                }

                cancelOperation (wait->op);

                return;
            }

            if (wait->ending)
            {
                result = wait->result;
            }

            WaitHandler handler = std::move (wait->waitHandler);
            releaseOperation (wait);

            if (handler)
            {
                handler (result, false);
            }
        }

        /**
         * @brief get the allocator, created on first use.
         * @return allocator, nullptr on failure.
         */
        Allocator* allocator () noexcept
        {
            if (JOIN_UNLIKELY (_allocator == nullptr))
            {
                try
                {
                    _allocator = new Allocator ();
                    _owner = true;
                }
                catch (...)  // LCOV_EXCL_LINE
                {
                }
            }

            return _allocator;
        }

        /**
         * @brief allocate an operation in the allocator.
         * @return allocated operation, or nullptr if the allocator is exhausted.
         */
        template <class Op>
        Op* allocateOperation () noexcept
        {
            Allocator* ops = allocator ();
            if (JOIN_UNLIKELY (ops == nullptr))
            {
                return nullptr;  // LCOV_EXCL_LINE
            }

            if (JOIN_UNLIKELY (_descriptor == nullptr))
            {
                void* slot = ops->allocate (sizeof (IoDescriptor));
                if (JOIN_UNLIKELY (slot == nullptr))
                {
                    return nullptr;
                }

                _descriptor = new (slot) IoDescriptor ();
            }

            void* chunk = ops->allocate (sizeof (Op));
            if (JOIN_UNLIKELY (chunk == nullptr))
            {
                return nullptr;
            }

            Op* operation = new (chunk) Op;
            _ops[ops->getIndex (chunk)].store (&operation->op, std::memory_order_release);

            return operation;
        }

        /**
         * @brief return an operation to the allocator.
         * @param operation operation to release.
         */
        template <class Op>
        void releaseOperation (Op* operation) noexcept
        {
            _ops[_allocator->getIndex (operation)].store (nullptr, std::memory_order_release);

            operation->~Op ();
            _allocator->deallocate (operation);
        }

        /**
         * @brief suspend every operation in flight.
         */
        void suspendAll () noexcept
        {
            for (auto& slot : _ops)
            {
                IoOperation* op = slot.load (std::memory_order_acquire);
                if (op != nullptr)
                {
                    _proactor->suspend (*op);
                }
            }
        }

        /**
         * @brief resume every suspended operation, redirecting it to this handler.
         */
        void resumeAll () noexcept
        {
            for (auto& slot : _ops)
            {
                IoOperation* op = slot.load (std::memory_order_acquire);
                if (op != nullptr)
                {
                    _proactor->resume (*op, *this);
                }
            }
        }

        /**
         * @brief cancel every operation in flight.
         */
        void cancelAll () noexcept
        {
            for (auto& slot : _ops)
            {
                IoOperation* op = slot.load (std::memory_order_acquire);
                if (op != nullptr)
                {
                    cancelOperation (*op);
                }
            }
        }

        /**
         * @brief check if at least one operation is in flight or completing.
         * @return true if at least one operation is in flight or completing, false otherwise.
         */
        bool pendingAny () const noexcept
        {
            for (auto& slot : _ops)
            {
                IoOperation* op = slot.load (std::memory_order_acquire);
                if ((op != nullptr) && pending (*op))
                {
                    return true;
                }
            }

            return false;
        }

        /**
         * @brief cancel the given operation, if in flight.
         * @param op operation to cancel.
         * @return 0 on success, -1 on failure.
         */
        int cancelOperation (IoOperation& op) noexcept
        {
            if (!inFlight (op))
            {
                return 0;
            }

            if (_proactor->cancel (op, true, true) == -1)
            {
                return (lastError == Errc::NotFound) ? 0 : -1;
            }

            return 0;
        }

        /**
         * @brief get the socket descriptor, synchronized with the socket handle.
         * @return socket descriptor.
         */
        IoDescriptor& descriptor () noexcept
        {
            if (_descriptor->handle () != _socket.handle ())
            {
                _descriptor->handle (_socket.handle ());
            }

            return *_descriptor;
        }

        /**
         * @brief check if an operation is in flight.
         * @param op operation to check.
         * @return true if the operation is in flight, false otherwise.
         */
        bool inFlight (const IoOperation& op) const noexcept
        {
            return op.state.load (std::memory_order_acquire) == IoOperation::State::Submitted;
        }

        /**
         * @brief check if an operation is in flight or completing.
         * @param op operation to check.
         * @return true if the operation is in flight or completing, false otherwise.
         */
        bool pending (const IoOperation& op) const noexcept
        {
            IoOperation::State state = op.state.load (std::memory_order_acquire);

            return (state == IoOperation::State::Submitted) || (state == IoOperation::State::Busy);
        }

        /// proactor driving the operations.
        ProactorType* _proactor;

        /// underlying synchronous socket.
        Socket _socket;

        /// socket descriptor.
        IoDescriptor* _descriptor = nullptr;

        /// operations allocator.
        Allocator* _allocator = nullptr;

        /// owns the allocator.
        bool _owner = false;

        /// operations in flight.
        std::array<std::atomic<IoOperation*>, _slotCount> _ops{};
    };
}

#endif
