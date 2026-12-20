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

#ifndef JOIN_CORE_IO_BACKEND_EPOLL_IO_HPP
#define JOIN_CORE_IO_BACKEND_EPOLL_IO_HPP

// libjoin.
#include <join/io_backend_epoll.hpp>
#include <join/io_fixed_buffer.hpp>
#include <join/io_backend_aio.hpp>
#include <join/io_ring_buffer.hpp>
#include <join/io_descriptor.hpp>
#include <join/io_operation.hpp>
#include <join/io_policy.hpp>
#include <join/error.hpp>

// C++.
#include <initializer_list>
#include <system_error>
#include <type_traits>

// C.
#include <sys/epoll.h>
#include <sys/types.h>
#include <unistd.h>
#include <cstdint>
#include <poll.h>
#include <cerrno>
#include <ctime>

namespace join
{
#ifndef JOIN_HAS_IO_URING
    /**
     * @brief epoll I/O backend, emulating operations on descriptor readiness with an AIO fallback.
     */
    template <typename IoPolicy>
    class EpollIoBackend final
    {
    public:
        /// backend policy.
        using Policy = IoPolicy;

        /// backend completing submitted operations.
        static constexpr bool completion = true;

        /// registered I/O buffers.
        using FixedBuffer =
            std::conditional_t<has_fixed_buffer_v<IoPolicy>,
                               IoFixedBuffer<fixed_buffer_count_v<IoPolicy>, fixed_buffer_size_v<IoPolicy>>,
                               NoFixedBuffer>;

        /**
         * @brief create instance.
         * @throw std::system_error if setup fails.
         */
        EpollIoBackend ()
        {
            if (_epoll.add (_aio.handle (), &_aio, EPOLLIN) == -1)
            {
                throw std::system_error (lastError, "epoll_ctl failed");  // LCOV_EXCL_LINE
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        EpollIoBackend (const EpollIoBackend& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        EpollIoBackend (EpollIoBackend&& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        EpollIoBackend& operator= (const EpollIoBackend& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        EpollIoBackend& operator= (EpollIoBackend&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~EpollIoBackend () noexcept
        {
            _epoll.remove (_aio.handle (), &_aio);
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
            cancelAll ();
        }

        /**
         * @brief submit operation.
         * @param op operation to submit.
         * @return 0 on success, -1 on failure.
         */
        int submit (IoOperation& op) noexcept
        {
            if (op.code == IoOperation::Opcode::Fsync)
            {
                return _aio.submit (op);
            }

            IoDescriptor& descriptor = *op.descriptor;
            IoChannel& channel = descriptor.channel ();
            IoDirection& direction = channel.direction (op);

            if (JOIN_UNLIKELY (descriptor.events () == 0))
            {
                if (_epoll.add (descriptor.handle (), &descriptor, EPOLLIN | EPOLLET) == -1)
                {
                    if (JOIN_UNLIKELY (lastError != std::errc::operation_not_permitted))
                    {
                        return -1;
                    }

                    return _aio.submit (op);
                }

                descriptor.events (EPOLLIN | EPOLLET);
            }

            if (JOIN_UNLIKELY (op.multishot && (op.code == IoOperation::Opcode::Recv)))
            {
                IoRingBuffer* ring = _bufferRings.find (op.data.stream.group);

                if (JOIN_UNLIKELY (ring == nullptr))
                {
                    return -1;
                }

                op.data.stream.ring = ring;
                ring->bind ();
            }

            if (JOIN_UNLIKELY (op.multishot && (op.code == IoOperation::Opcode::RecvMsg)))
            {
                IoRingBuffer* ring = _bufferRings.find (op.data.msg.group);

                if (JOIN_UNLIKELY (ring == nullptr))
                {
                    return -1;
                }

                if (JOIN_UNLIKELY ((op.data.msg.namelen + op.data.msg.controllen) >= ring->size ()))
                {
                    lastError = make_error_code (Errc::InvalidParam);
                    return -1;
                }

                op.data.msg.ring = ring;
                ring->bind ();
            }

            if (direction.empty () && channel.runnable (direction))
            {
                int result = execute (op);

                if (result != -EAGAIN)
                {
                    enqueue (op, result);
                    return 0;
                }

                if (JOIN_UNLIKELY ((&direction == &channel.write ()) && ((descriptor.events () & EPOLLOUT) == 0)))
                {
                    if (_epoll.modify (descriptor.handle (), &descriptor, EPOLLIN | EPOLLOUT | EPOLLET) == -1)
                    {
                        return -1;  // LCOV_EXCL_LINE
                    }

                    descriptor.events (EPOLLIN | EPOLLOUT | EPOLLET);
                }

                direction.ready (false);
            }

            if (channel.empty ())
            {
                descriptor.link (_descriptors);
            }

            direction.push (op);

            return 0;
        }

        /**
         * @brief cancel operation.
         * @param op operation to cancel.
         * @return 0 on success, -1 on failure.
         */
        int cancel (IoOperation& op) noexcept
        {
            IoDescriptor& descriptor = *op.descriptor;
            IoChannel& channel = descriptor.channel ();
            IoDirection& direction = channel.direction (op);

            if (JOIN_UNLIKELY (!direction.remove (op)))
            {
                if (op.more)
                {
                    op.more = false;
                    return 0;
                }

                lastError = make_error_code (Errc::NotFound);
                return -1;
            }

            release (descriptor, op, -ECANCELED);

            return 0;
        }

        /**
         * @brief detach a descriptor and cancel its pending operations.
         * @param descriptor descriptor to detach, before closing its handle.
         * @return 0 on success, -1 on failure.
         */
        int detach (IoDescriptor& descriptor) noexcept
        {
            cancelPending (descriptor);

            for (IoOperation* op = _head; op != nullptr; op = op->next)
            {
                if (op->descriptor == &descriptor)
                {
                    op->more = false;
                }
            }

            if (descriptor.events () == 0)
            {
                return 0;
            }

            descriptor.events (0);

            return _epoll.remove (descriptor.handle (), &descriptor);
        }

        /**
         * @brief flush pending submissions to the kernel.
         * @return 0 on success, -1 on failure.
         */
        int flush () noexcept
        {
            return 0;
        }

        /**
         * @brief dispatch the ready descriptors and the completed operations without waiting.
         * @param handler handler called with operation and result.
         * @return number of events and completions.
         */
        template <typename Handler>
        int poll (Handler&& handler) noexcept
        {
            timespec zero = {};
            return wait (&zero, std::forward<Handler> (handler));
        }

        /**
         * @brief wait for ready descriptors, then dispatch the completed operations.
         * @param timeout wait timeout, nullptr to wait indefinitely.
         * @param handler handler called with operation and result.
         * @return number of events and completions.
         */
        template <typename Handler>
        int wait (const timespec* timeout, Handler&& handler) noexcept
        {
            timespec zero = {};

            if (_head != nullptr)
            {
                timeout = &zero;
            }

            int count = _epoll.wait (timeout, [this] (void* data, uint32_t events) {
                dispatch (data, events);
            });

            return count + complete (std::forward<Handler> (handler));
        }

        /**
         * @brief reap completed operations.
         * @param handler handler called with operation and result.
         * @return number of completions reaped.
         */
        template <typename Handler>
        int complete (Handler&& handler) noexcept
        {
            IoOperation* last = _tail;
            IoOperation* op = nullptr;
            int count = 0;

            while (op != last)
            {
                op = _head;
                _head = op->next;

                if (_head == nullptr)
                {
                    _tail = nullptr;
                }

                bool more = op->more;
                int result = op->result;
                bool canceled = op->multishot && !more && (result > 0);
                IoRingBuffer* ring = nullptr;
                uint16_t bid = 0;

                if (JOIN_UNLIKELY (op->multishot && (op->code == IoOperation::Opcode::Recv)))
                {
                    ring = op->data.stream.ring;
                    bid = op->data.stream.bid;
                }

                if (JOIN_UNLIKELY (op->multishot && (op->code == IoOperation::Opcode::RecvMsg)))
                {
                    ring = op->data.msg.ring;
                    bid = op->data.msg.bid;
                }

                if (more)
                {
                    rearm (*op);
                }

                op->more = more || canceled;
                handler (*op, result);
                ++count;

                if (JOIN_UNLIKELY ((ring != nullptr) && (result >= 0)))
                {
                    ring->recycle (bid);
                }

                if (JOIN_UNLIKELY (canceled))
                {
                    op->more = false;
                    handler (*op, -ECANCELED);
                }

                if (JOIN_UNLIKELY ((ring != nullptr) && !more))
                {
                    ring->unbind ();
                }

                if (more && op->more && (op->code != IoOperation::Opcode::Poll))
                {
                    resume (*op);
                }
            }

            return count;
        }

        /**
         * @brief wake the event loop up.
         * @return 0 on success, -1 on failure.
         */
        int notify () noexcept
        {
            return _epoll.notify ();
        }

        /**
         * @brief check if operations are in flight or waiting for completion.
         * @return true if operations are in flight or waiting for completion.
         */
        bool pending () const noexcept
        {
            return (_descriptors != nullptr) || _aio.pending () || (_head != nullptr);
        }

        /**
         * @brief cancel all in-flight operations.
         */
        void cancelAll () noexcept
        {
            while (_descriptors != nullptr)
            {
                cancelPending (*_descriptors);
            }

            for (IoOperation* op = _head; op != nullptr; op = op->next)
            {
                op->more = false;
            }
        }

        /**
         * @brief get registered I/O buffers.
         * @return registered I/O buffers.
         */
        FixedBuffer& fixedBuffer () noexcept
            requires has_fixed_buffer_v<IoPolicy>
        {
            return _fixedBuffer;
        }

        /**
         * @brief get the provided buffer rings.
         * @return provided buffer rings.
         */
        IoRingBuffers& bufferRings () noexcept
        {
            return _bufferRings;
        }

    private:
        /**
         * @brief dispatch a single event to its descriptor.
         * @param data registered descriptor.
         * @param events ready events.
         */
        void dispatch (void* data, uint32_t events) noexcept
        {
            if (data == &_aio)
            {
                _aio.reap ([this] (IoOperation& op, int result) {
                    enqueue (op, result);
                });
                return;
            }

            IoDescriptor& descriptor = *static_cast<IoDescriptor*> (data);

            IoChannel& channel = descriptor.channel ();

            if ((events & (EPOLLOUT | EPOLLERR | EPOLLHUP)) != 0)
            {
                channel.write ().ready (true);
                process (descriptor, channel.write ());
            }

            if ((events & (EPOLLIN | EPOLLERR | EPOLLHUP)) != 0)
            {
                channel.read ().ready (true);
                process (descriptor, channel.read ());
            }
        }

        /**
         * @brief execute operation.
         * @param op operation to execute.
         * @return number of bytes transferred, or negative errno on failure.
         */
        int execute (IoOperation& op) noexcept
        {
            static_assert (sizeof (off_t) == 8, "off_t must be 64 bits");

            for (;;)
            {
                ssize_t n = -1;

                switch (op.code)
                {
                    case IoOperation::Opcode::Poll:
                        {
                            pollfd entry{.fd = op.descriptor->handle (),
                                         .events = static_cast<short> (op.data.poll.events),
                                         .revents = 0};
                            n = ::poll (&entry, 1, 0);
                            if (n == 0)
                            {
                                return -EAGAIN;
                            }
                            if (n == 1)
                            {
                                return entry.revents;
                            }
                        }
                        break;

                    case IoOperation::Opcode::Accept:
                        n = ::accept4 (op.descriptor->handle (), op.data.accept.addr, op.data.accept.addrlen, op.flags);
                        break;

                    case IoOperation::Opcode::Connect:
                        n = ::connect (op.descriptor->handle (), op.data.connect.addr, op.data.connect.addrlen);
                        if ((n == -1) && ((errno == EINPROGRESS) || (errno == EALREADY)))
                        {
                            return -EAGAIN;
                        }
                        if ((n == -1) && (errno == EISCONN))
                        {
                            return 0;
                        }
                        break;

                    case IoOperation::Opcode::Read:
                        if (op.data.rw.offset != -1)
                        {
                            n = ::pread (op.descriptor->handle (), op.data.rw.buf, op.data.rw.len,
                                         static_cast<off_t> (op.data.rw.offset));
                        }
                        if ((op.data.rw.offset == -1) || JOIN_UNLIKELY ((n == -1) && (errno == ESPIPE)))
                        {
                            n = ::read (op.descriptor->handle (), op.data.rw.buf, op.data.rw.len);
                        }
                        break;

                    case IoOperation::Opcode::Write:
                        if (op.data.rw.offset != -1)
                        {
                            n = ::pwrite (op.descriptor->handle (), op.data.rw.buf, op.data.rw.len,
                                          static_cast<off_t> (op.data.rw.offset));
                        }
                        if ((op.data.rw.offset == -1) || JOIN_UNLIKELY ((n == -1) && (errno == ESPIPE)))
                        {
                            n = ::write (op.descriptor->handle (), op.data.rw.buf, op.data.rw.len);
                        }
                        break;

                    case IoOperation::Opcode::Fsync:
                        return -EINVAL;  // LCOV_EXCL_LINE

                    case IoOperation::Opcode::RecvMsg:
                        if (op.multishot)
                        {
                            int bid = op.data.msg.ring->select ();
                            if (bid == -1)
                            {
                                return -ENOBUFS;
                            }
                            op.data.msg.bid = static_cast<uint16_t> (bid);
                            char* base = static_cast<char*> (op.data.msg.ring->get (op.data.msg.bid));
                            uint32_t reserved = op.data.msg.namelen + op.data.msg.controllen;
                            op.data.msg.msg->msg_name = base;
                            op.data.msg.msg->msg_namelen = op.data.msg.namelen;
                            op.data.msg.msg->msg_control = base + op.data.msg.namelen;
                            op.data.msg.msg->msg_controllen = op.data.msg.controllen;
                            op.data.msg.msg->msg_iov->iov_base = base + reserved;
                            op.data.msg.msg->msg_iov->iov_len = op.data.msg.ring->size () - reserved;
                            op.data.msg.msg->msg_iovlen = 1;
                            op.data.msg.msg->msg_flags = 0;
                        }
                        n = ::recvmsg (op.descriptor->handle (), op.data.msg.msg, op.flags | MSG_DONTWAIT);
                        if (op.multishot && (n < 0))
                        {
                            op.data.msg.ring->recycle (op.data.msg.bid);
                        }
                        if (op.multishot && (n >= 0))
                        {
                            op.data.msg.msg->msg_iov->iov_len = static_cast<size_t> (n);
                            if (op.data.msg.msg->msg_controllen < sizeof (cmsghdr))
                            {
                                op.data.msg.msg->msg_control = nullptr;
                            }
                        }
                        break;

                    case IoOperation::Opcode::SendMsg:
                    case IoOperation::Opcode::SendMsgZc:
                        n = ::sendmsg (op.descriptor->handle (), op.data.msg.msg, op.flags | MSG_DONTWAIT);
                        break;

                    case IoOperation::Opcode::Recv:
                        if (op.multishot)
                        {
                            int bid = op.data.stream.ring->select ();
                            if (bid == -1)
                            {
                                return -ENOBUFS;
                            }
                            op.data.stream.bid = static_cast<uint16_t> (bid);
                            op.data.stream.buf = op.data.stream.ring->get (op.data.stream.bid);
                            op.data.stream.len = op.data.stream.ring->size ();
                        }
                        n = ::recv (op.descriptor->handle (), op.data.stream.buf, op.data.stream.len,
                                    op.flags | MSG_DONTWAIT);
                        if (op.multishot && (n < 0))
                        {
                            op.data.stream.ring->recycle (op.data.stream.bid);
                        }
                        break;

                    case IoOperation::Opcode::Send:
                    case IoOperation::Opcode::SendZc:
                        n = ::send (op.descriptor->handle (), op.data.stream.buf, op.data.stream.len,
                                    op.flags | MSG_DONTWAIT);
                        break;
                }

                if (JOIN_UNLIKELY ((n == -1) && (errno == EINTR)))
                {
                    continue;  // LCOV_EXCL_LINE
                }

                if (n == -1)
                {
                    return -errno;
                }

                return static_cast<int> (n);
            }
        }

        /**
         * @brief execute pending operations until EAGAIN.
         * @param descriptor descriptor.
         * @param direction direction.
         */
        void process (IoDescriptor& descriptor, IoDirection& direction) noexcept
        {
            while (!direction.empty () && descriptor.channel ().runnable (direction))
            {
                IoOperation& op = *direction.front ();

                int result = execute (op);
                if (result == -EAGAIN)
                {
                    direction.ready (false);
                    return;
                }

                direction.pop ();
                release (descriptor, op, result);
            }
        }

        /**
         * @brief complete a removed operation.
         * @param descriptor descriptor.
         * @param op operation.
         * @param result result.
         */
        void release (IoDescriptor& descriptor, IoOperation& op, int result) noexcept
        {
            if (descriptor.channel ().empty ())
            {
                descriptor.unlink (_descriptors);
            }

            enqueue (op, result);
        }

        /**
         * @brief requeue a multishot operation.
         * @param op operation.
         */
        void rearm (IoOperation& op) noexcept
        {
            IoDescriptor& descriptor = *op.descriptor;
            IoChannel& channel = descriptor.channel ();
            IoDirection& direction = channel.direction (op);

            if (channel.empty ())
            {
                descriptor.link (_descriptors);
            }

            direction.push (op);
        }

        /**
         * @brief process the direction of a rearmed operation.
         * @param op operation.
         */
        void resume (IoOperation& op) noexcept
        {
            IoDescriptor& descriptor = *op.descriptor;
            IoDirection& direction = descriptor.channel ().direction (op);

            if (direction.ready ())
            {
                process (descriptor, direction);
            }
        }

        /**
         * @brief cancel the pending operations of a descriptor.
         * @param descriptor descriptor.
         */
        void cancelPending (IoDescriptor& descriptor) noexcept
        {
            for (IoDirection* direction : {&descriptor.channel ().read (), &descriptor.channel ().write ()})
            {
                while (!direction->empty ())
                {
                    IoOperation& op = *direction->front ();
                    direction->pop ();
                    release (descriptor, op, -ECANCELED);
                }
            }
        }

        /**
         * @brief queue an operation completion.
         * @param op completed operation.
         * @param result operation result.
         */
        void enqueue (IoOperation& op, int result) noexcept
        {
            op.result = result;
            op.more = op.multishot && ((result > 0) || ((result == 0) && (op.code == IoOperation::Opcode::Accept)));
            op.next = nullptr;

            if (_tail != nullptr)
            {
                _tail->next = &op;
            }
            else
            {
                _head = &op;
            }

            _tail = &op;
        }

        /// registered I/O buffers.
        [[no_unique_address]] FixedBuffer _fixedBuffer;

        /// provided buffer rings by group.
        IoRingBuffers _bufferRings;

        /// epoll backend.
        EpollBackend<IoPolicy> _epoll;

        /// asynchronous I/O backend.
        AioBackend<IoPolicy> _aio;

        /// descriptors with a pending operation.
        IoDescriptor* _descriptors = nullptr;

        /// first completed operation.
        IoOperation* _head = nullptr;

        /// last completed operation.
        IoOperation* _tail = nullptr;
    };
#endif
}

#endif
