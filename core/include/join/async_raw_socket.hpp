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

#ifndef JOIN_CORE_ASYNC_RAW_SOCKET_HPP
#define JOIN_CORE_ASYNC_RAW_SOCKET_HPP

// libjoin.
#include <join/async_operation.hpp>
#include <join/async_socket.hpp>
#include <join/raw_socket.hpp>
#include <join/function.hpp>
#include <join/utils.hpp>

// C++.
#include <system_error>
#include <utility>
#include <chrono>
#include <string>

// C.
#include <sys/socket.h>
#include <cstddef>
#include <cstring>

namespace join
{
    /**
     * @brief asynchronous raw socket class.
     */
    template <class Protocol, class ProactorType, class Allocator>
    class BasicAsyncRawSocket : public BasicAsyncSocket<Protocol, ProactorType, Allocator>
    {
    public:
        using Socket = typename Protocol::Socket;
        using Endpoint = typename Protocol::Endpoint;
        using Option = typename Socket::Option;
        using TimePoint = typename ProactorType::TimePoint;
        using AsyncConnect = BasicAsyncConnect<Protocol, ProactorType>;
        using ConnectHandler = typename AsyncConnect::Connect;
        using AsyncDisconnect = BasicAsyncDisconnect<Protocol, ProactorType>;
        using DisconnectHandler = typename AsyncDisconnect::Disconnect;
        using AsyncRead = BasicAsyncSocketRead<Protocol, ProactorType>;
        using ReadHandler = typename AsyncRead::Read;
        using ReadFromHandler = typename AsyncRead::ReadFrom;
        using AsyncWrite = BasicAsyncSocketWrite<Protocol, ProactorType>;
        using WriteHandler = typename AsyncWrite::Write;

        /**
         * @brief create the socket instance.
         * @param proactor proactor driving the operations.
         * @throw std::system_error if mmap fails.
         * @throw std::bad_alloc if the allocator cannot be created.
         */
        explicit BasicAsyncRawSocket (ProactorType& proactor = ProactorThread::proactor ())
        : BasicAsyncSocket<Protocol, ProactorType, Allocator> (proactor)
        {
        }

        /**
         * @brief create the socket instance adopting an already opened socket.
         * @param sock socket to adopt.
         * @param proactor proactor driving the operations.
         * @throw std::system_error if mmap fails.
         * @throw std::bad_alloc if the allocator cannot be created.
         */
        explicit BasicAsyncRawSocket (Socket&& sock, ProactorType& proactor = ProactorThread::proactor ())
        : BasicAsyncSocket<Protocol, ProactorType, Allocator> (std::move (sock), proactor)
        {
        }

        /**
         * @brief create instance with a caller allocator.
         * @param allocator caller allocator.
         * @param proactor proactor driving the operations.
         */
        explicit BasicAsyncRawSocket (Allocator& allocator, ProactorType& proactor = ProactorThread::proactor ())
        : BasicAsyncSocket<Protocol, ProactorType, Allocator> (allocator, proactor)
        {
        }

        /**
         * @brief adopt a socket with a caller allocator.
         * @param sock socket to adopt.
         * @param allocator caller allocator.
         * @param proactor proactor driving the operations.
         */
        BasicAsyncRawSocket (Socket&& sock, Allocator& allocator, ProactorType& proactor = ProactorThread::proactor ())
        : BasicAsyncSocket<Protocol, ProactorType, Allocator> (std::move (sock), allocator, proactor)
        {
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        BasicAsyncRawSocket (const BasicAsyncRawSocket& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to assign.
         * @return assigned object.
         */
        BasicAsyncRawSocket& operator= (const BasicAsyncRawSocket& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        BasicAsyncRawSocket (BasicAsyncRawSocket&& other) noexcept
        : BasicAsyncRawSocket (std::move (other), true)
        {
        }

    protected:
        /**
         * @brief move constructor.
         * @param other other object to move.
         * @param resume resume the operations moved.
         */
        BasicAsyncRawSocket (BasicAsyncRawSocket&& other, bool resume) noexcept
        : BasicAsyncSocket<Protocol, ProactorType, Allocator> (std::move (other))
        {
            if (resume)
            {
                this->resumeAll ();
            }
        }

    public:
        /**
         * @brief move assignment operator.
         * @param other other object to assign.
         * @return assigned object.
         */
        BasicAsyncRawSocket& operator= (BasicAsyncRawSocket&& other) noexcept
        {
            BasicAsyncSocket<Protocol, ProactorType, Allocator>::operator= (std::move (other));

            this->resumeAll ();

            return *this;
        }

        /**
         * @brief destroy the socket instance.
         */
        virtual ~BasicAsyncRawSocket ()
        {
            this->close ();
        }

        /**
         * @brief assign the specified endpoint to the socket.
         * @param endpoint endpoint to assign to the socket.
         * @return 0 on success, -1 on failure.
         */
        int bind (const Endpoint& endpoint) noexcept
        {
            return this->_socket.bind (endpoint);
        }

        /**
         * @brief assign the specified device to the socket.
         * @param device device name.
         * @return 0 on success, -1 on failure.
         */
        int bindToDevice (const std::string& device) noexcept
        {
            return this->_socket.bindToDevice (device);
        }

        /**
         * @brief get the number of readable bytes.
         * @return the number of readable bytes, -1 on failure.
         */
        int canRead () const noexcept
        {
            return this->_socket.canRead ();
        }

        /**
         * @brief cancel the connect operation in flight, if any.
         * @return 0 on success, -1 on failure.
         */
        int cancelConnect () noexcept
        {
            typename ProactorType::InvokeHandler fn = [this] () {
                for (auto& slot : this->_ops)
                {
                    IoOperation* op = slot.load (std::memory_order_acquire);

                    if ((op != nullptr) &&
                        (static_cast<IoOperation::Opcode> (op->code) == IoOperation::Opcode::Connect))
                    {
                        return this->cancelOperation (*op);
                    }
                }

                return 0;
            };

            if (this->_proactor->isRunning ())
            {
                return this->_proactor->invoke (&fn);
            }

            return fn ();
        }

        /**
         * @brief start an asynchronous read.
         * @param handler handler invoked on completion.
         * @param data buffer used to store the data received, valid until the handler is invoked.
         * @param maxSize maximum number of bytes to read.
         * @param flush flush the submission queue.
         * @param link link this operation to the next one submitted.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncRead (ReadHandler handler, char* data, size_t maxSize, bool flush = true,
                           bool link = false) noexcept
        {
            return asyncRead (std::move (handler), data, maxSize, TimePoint::max (), flush, link);
        }

        /**
         * @brief start an asynchronous read, giving up after the given duration.
         * @param handler handler invoked on completion.
         * @param data buffer used to store the data received, valid until the handler is invoked.
         * @param maxSize maximum number of bytes to read.
         * @param timeout maximum time granted to the operation.
         * @param flush flush the submission queue.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncRead (ReadHandler handler, char* data, size_t maxSize, std::chrono::nanoseconds timeout,
                           bool flush = true) noexcept
        {
            return asyncRead (std::move (handler), data, maxSize, std::chrono::steady_clock::now () + timeout, flush);
        }

        /**
         * @brief start an asynchronous read, giving up at the given time point.
         * @param handler handler invoked on completion.
         * @param data buffer used to store the data received, valid until the handler is invoked.
         * @param maxSize maximum number of bytes to read.
         * @param deadline time point at which to give up, max to wait indefinitely.
         * @param flush flush the submission queue.
         * @param link link this operation to the next one submitted.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncRead (ReadHandler handler, char* data, size_t maxSize, TimePoint deadline, bool flush = true,
                           bool link = false) noexcept
        {
            if (JOIN_UNLIKELY (!this->_socket.opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            AsyncRead* read = allocateRead ();
            if (JOIN_UNLIKELY (read == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            read->readHandler = std::move (handler);
            read->iov.iov_base = data;
            read->iov.iov_len = maxSize;
            read->msg.msg_name = nullptr;
            read->msg.msg_namelen = 0;
            read->msg.msg_iov = &read->iov;
            read->msg.msg_iovlen = 1;
            read->msg.msg_control = nullptr;
            read->msg.msg_controllen = 0;
            read->msg.msg_flags = 0;
            read->op = IoOperation::makeRecvmsg (this->descriptor (), &read->msg, 0, this, link);
            read->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            size_t index = this->_allocator->getIndex (read);

            if (this->_proactor->submit (read->op, deadline, flush, false) == -1)
            {
                // LCOV_EXCL_START
                this->releaseOperation (read);
                return -1;
                // LCOV_EXCL_STOP
            }

            return static_cast<ssize_t> (index);
        }

        /**
         * @brief start an asynchronous multishot read, staying armed until cancelled or failed.
         * @param handler handler invoked on each completion, the buffer being valid during the call only.
         * @param group provided buffer group to receive into, registered on the proactor.
         * @param flush flush the submission queue.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncReadMulti (ReadHandler handler, uint16_t group, bool flush = true) noexcept
        {
            if (JOIN_UNLIKELY (!this->_socket.opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            AsyncRead* read = allocateRead ();
            if (JOIN_UNLIKELY (read == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            read->readHandler = std::move (handler);
            read->op = IoOperation::makeRecvMulti (this->descriptor (), group, 0, this);
            read->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            size_t index = this->_allocator->getIndex (read);

            if (this->_proactor->submit (read->op, flush, false) == -1)
            {
                // LCOV_EXCL_START
                this->releaseOperation (read);
                return -1;
                // LCOV_EXCL_STOP
            }

            return static_cast<ssize_t> (index);
        }

        /**
         * @brief start an asynchronous write.
         * @param handler handler invoked on completion.
         * @param data data buffer to send, valid until the handler is invoked.
         * @param size number of bytes to write.
         * @param flush flush the submission queue.
         * @param link link this operation to the next one submitted.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncWrite (WriteHandler handler, const char* data, size_t size, bool flush = true,
                            bool link = false) noexcept
        {
            return asyncWrite (std::move (handler), data, size, TimePoint::max (), flush, link);
        }

        /**
         * @brief start an asynchronous write, giving up after the given duration.
         * @param handler handler invoked on completion.
         * @param data data buffer to send, valid until the handler is invoked.
         * @param size number of bytes to write.
         * @param timeout maximum time granted to the operation.
         * @param flush flush the submission queue.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncWrite (WriteHandler handler, const char* data, size_t size, std::chrono::nanoseconds timeout,
                            bool flush = true) noexcept
        {
            return asyncWrite (std::move (handler), data, size, std::chrono::steady_clock::now () + timeout, flush);
        }

        /**
         * @brief start an asynchronous write, giving up at the given time point.
         * @param handler handler invoked on completion.
         * @param data data buffer to send, valid until the handler is invoked.
         * @param size number of bytes to write.
         * @param deadline time point at which to give up, max to wait indefinitely.
         * @param flush flush the submission queue.
         * @param link link this operation to the next one submitted.
         * @return index of the operation on success, -1 on failure.
         */
        ssize_t asyncWrite (WriteHandler handler, const char* data, size_t size, TimePoint deadline, bool flush = true,
                            bool link = false) noexcept
        {
            if (JOIN_UNLIKELY (!this->_socket.opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            AsyncWrite* write = allocateWrite ();
            if (JOIN_UNLIKELY (write == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            write->writeHandler = std::move (handler);
            write->iov.iov_base = const_cast<char*> (data);
            write->iov.iov_len = size;
            write->msg.msg_name = nullptr;
            write->msg.msg_namelen = 0;
            write->msg.msg_iov = &write->iov;
            write->msg.msg_iovlen = 1;
            write->msg.msg_control = nullptr;
            write->msg.msg_controllen = 0;
            write->msg.msg_flags = 0;
            write->op = IoOperation::makeSendmsg (this->descriptor (), &write->msg, MSG_NOSIGNAL, this, link);
            write->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            size_t index = this->_allocator->getIndex (write);

            if (this->_proactor->submit (write->op, deadline, flush, false) == -1)
            {
                // LCOV_EXCL_START
                this->releaseOperation (write);
                return -1;
                // LCOV_EXCL_STOP
            }

            return static_cast<ssize_t> (index);
        }

        /**
         * @brief set the given option to the given value.
         * @param option socket option.
         * @param value option value.
         * @return 0 on success, -1 on failure.
         */
        int setOption (Option option, int value) noexcept
        {
            return this->_socket.setOption (option, value);
        }

    protected:
        /**
         * @brief invoke the completion handler of the given operation, then release it.
         * @param op completed operation.
         * @param code error code reported by the kernel.
         * @param size number of bytes transferred.
         */
        void dispatch (IoOperation& op, const std::error_code& code, size_t size) noexcept override
        {
            IoOperation::Opcode opcode = static_cast<IoOperation::Opcode> (op.code);

            if ((opcode == IoOperation::Opcode::RecvMsg) || (opcode == IoOperation::Opcode::Recv))
            {
                completeRead (reinterpret_cast<AsyncRead*> (&op), code, size);
            }
            else if ((opcode == IoOperation::Opcode::SendMsg) || (opcode == IoOperation::Opcode::Send) ||
                     (opcode == IoOperation::Opcode::SendZc))
            {
                completeWrite (reinterpret_cast<AsyncWrite*> (&op), code, size);
            }
            else if (opcode == IoOperation::Opcode::Connect)
            {
                completeConnect (reinterpret_cast<AsyncConnect*> (&op), code);
            }
            else if (opcode == IoOperation::Opcode::Read)
            {
                completeDisconnect (reinterpret_cast<AsyncDisconnect*> (&op), code, size);
            }
            else
            {
                BasicAsyncSocket<Protocol, ProactorType, Allocator>::dispatch (op, code, size);
            }
        }

        /**
         * @brief invoke the connect completion handler.
         * @param code error code reported by the kernel.
         */
        void completeConnect (AsyncConnect* connect, const std::error_code& code) noexcept
        {
            ConnectHandler handler = std::move (connect->connectHandler);

            if (code)
            {
                this->cancelAll ();
                this->_proactor->detach (*this->_descriptor);
                this->_socket.close ();
                this->_descriptor->handle (-1);
            }
            else
            {
                this->_socket._state = Socket::Connected;
            }

            this->releaseOperation (connect);

            if (JOIN_LIKELY (handler))
            {
                handler (code);
            }
        }

        /**
         * @brief discard the data received until the end of stream, then invoke the disconnect handler.
         * @param disconnect completed disconnect operation.
         * @param code error code reported by the kernel.
         * @param size number of bytes discarded.
         */
        void completeDisconnect (AsyncDisconnect* disconnect, const std::error_code& code, size_t size) noexcept
        {
            std::error_code result = code;

            if (!result && (size > 0))
            {
                if (JOIN_LIKELY (this->_proactor->submit (disconnect->op, disconnect->deadline, true, false) == 0))
                {
                    return;
                }

                result = lastError;  // LCOV_EXCL_LINE
            }

            if (result != std::errc::timed_out)
            {
                ::shutdown (this->_socket.handle (), SHUT_RD);
                this->_socket._state = Socket::Disconnected;
            }

            DisconnectHandler handler = std::move (disconnect->disconnectHandler);

            this->releaseOperation (disconnect);

            if (JOIN_LIKELY (handler))
            {
                handler (result);
            }
        }

        /**
         * @brief invoke the read completion handler.
         * @param read completed read operation.
         * @param code error code reported by the kernel.
         * @param size number of bytes received.
         */
        void completeRead (AsyncRead* read, const std::error_code& code, size_t size) noexcept
        {
            std::error_code result = code;
            const char* data = nullptr;
            bool truncated = false;

            switch (static_cast<IoOperation::Opcode> (read->op.code))
            {
                case IoOperation::Opcode::Recv:
                    data = static_cast<const char*> (read->op.data.stream.buf);
                    if (JOIN_UNLIKELY (read->op.flags & MSG_WAITALL))
                    {
                        if (!result && (size > 0) && (size < read->op.data.stream.len))
                        {
                            read->op.data.stream.buf = static_cast<char*> (read->op.data.stream.buf) + size;
                            read->op.data.stream.len -= size;

                            if (JOIN_LIKELY (this->_proactor->submit (read->op, read->deadline, true, false) == 0))
                            {
                                return;
                            }

                            result = lastError;  // LCOV_EXCL_LINE
                        }

                        if (JOIN_UNLIKELY (!result && (size == 0)))
                        {
                            result = make_error_code (Errc::ConnectionClosed);
                        }

                        data = static_cast<const char*> (read->iov.iov_base);
                        size += static_cast<size_t> (static_cast<const char*> (read->op.data.stream.buf) - data);
                    }
                    else if (JOIN_UNLIKELY ((this->_socket.type () != SOCK_STREAM) && !read->op.multishot &&
                                            (size > read->op.data.stream.len)))
                    {
                        truncated = true;
                        size = read->op.data.stream.len;
                    }
                    break;

                default:
                    data = static_cast<const char*> (read->msg.msg_iov->iov_base);
                    truncated = (read->msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0;
                    break;
            }

            if (this->_socket.type () == SOCK_STREAM)
            {
                if (JOIN_UNLIKELY (!result && (size == 0)))
                {
                    result = make_error_code (Errc::ConnectionClosed);
                }
            }
            else if (JOIN_UNLIKELY (!result && truncated))
            {
                result = make_error_code (Errc::MessageTooLong);
            }

            Endpoint from;

            if (read->msg.msg_name != nullptr)
            {
                from = Endpoint (static_cast<const struct sockaddr*> (read->msg.msg_name), read->msg.msg_namelen);
            }

            const char* control = nullptr;
            size_t controlSize = 0;

            if ((read->msg.msg_control != nullptr) && (read->msg.msg_controllen > 0))
            {
                control = static_cast<const char*> (read->msg.msg_control);
                controlSize = read->msg.msg_controllen;
            }

            if (read->op.more)
            {
                if (read->readFromHandler)
                {
                    read->readFromHandler (result, data, size, from, control, controlSize, true);
                }
                else if (JOIN_LIKELY (read->readHandler))
                {
                    read->readHandler (result, data, size, true);
                }

                return;
            }

            ReadHandler handler = std::move (read->readHandler);
            ReadFromHandler fromHandler = std::move (read->readFromHandler);

            this->releaseOperation (read);

            if (fromHandler)
            {
                fromHandler (result, data, size, from, control, controlSize, false);
            }
            else if (JOIN_LIKELY (handler))
            {
                handler (result, data, size, false);
            }
        }

        /**
         * @brief invoke the write completion handler.
         * @param code error code reported by the kernel.
         * @param size number of bytes sent.
         */
        void completeWrite (AsyncWrite* write, const std::error_code& code, size_t size) noexcept
        {
            std::error_code result = code;

            if (JOIN_UNLIKELY (write->op.flags & MSG_WAITALL))
            {
                if (!result && (size > 0) && (size < write->op.data.stream.len))
                {
                    write->op.data.stream.buf = static_cast<char*> (write->op.data.stream.buf) + size;
                    write->op.data.stream.len -= size;

                    if (JOIN_LIKELY (this->_proactor->submit (write->op, write->deadline, true, false) == 0))
                    {
                        return;
                    }

                    result = lastError;  // LCOV_EXCL_LINE
                }

                size += static_cast<size_t> (static_cast<const char*> (write->op.data.stream.buf) -
                                             static_cast<const char*> (write->iov.iov_base));
            }

            WriteHandler handler = std::move (write->writeHandler);

            if (JOIN_LIKELY (!write->op.multishot))
            {
                this->releaseOperation (write);
            }

            if (JOIN_LIKELY (handler))
            {
                handler (result, size);
            }
        }

        /**
         * @brief allocate a read operation in the allocator.
         * @return allocated read operation, or nullptr if the allocator is exhausted.
         */
        AsyncRead* allocateRead () noexcept
        {
            return this->template allocateOperation<AsyncRead> ();
        }

        /**
         * @brief allocate a write operation in the allocator.
         * @return allocated write operation, or nullptr if the allocator is exhausted.
         */
        AsyncWrite* allocateWrite () noexcept
        {
            return this->template allocateOperation<AsyncWrite> ();
        }
    };
}

#endif
