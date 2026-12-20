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


#ifndef JOIN_CORE_IO_BACKEND_URING_IO_HPP
#define JOIN_CORE_IO_BACKEND_URING_IO_HPP

// libjoin.
#include <join/io_fixed_buffer.hpp>
#include <join/io_ring_buffer.hpp>
#include <join/io_descriptor.hpp>
#include <join/io_operation.hpp>
#include <join/io_policy.hpp>
#include <join/backoff.hpp>
#include <join/error.hpp>

// Libraries.
#include <liburing.h>

// C++.
#include <system_error>
#include <type_traits>
#include <atomic>

// C.
#include <sys/eventfd.h>
#include <unistd.h>
#include <cstdint>
#include <cerrno>
#include <ctime>

namespace join
{
    /**
     * @brief io_uring I/O backend.
     */
    template <typename IoPolicy>
    class UringIoBackend final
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
        UringIoBackend ()
        {
            static_assert (has_spin_v<IoPolicy> || !has_sqpoll_v<IoPolicy>, "spin required for sq poll policy");

            if constexpr (!has_spin_v<IoPolicy>)
            {
                _notifier.handle (::eventfd (0, EFD_NONBLOCK | EFD_CLOEXEC));
                if (_notifier.handle () == -1)
                {
                    throw std::system_error (errno, std::system_category (), "eventfd failed");  // LCOV_EXCL_LINE
                }

                _wakeupOp = IoOperation::makeRead (_notifier, &_wakeupBuf, sizeof (_wakeupBuf), nullptr);
            }

            io_uring_params params{};
            params.flags = IoPolicy::flags;

            if constexpr (has_cq_entries_v<IoPolicy>)
            {
                params.flags |= IORING_SETUP_CQSIZE;
                params.cq_entries = IoPolicy::cqEntries;
            }

            if constexpr (has_sq_thread_idle_v<IoPolicy>)
            {
                params.sq_thread_idle = IoPolicy::sqThreadIdle;
            }

            if constexpr (has_sq_thread_cpu_v<IoPolicy>)
            {
                params.flags |= IORING_SETUP_SQ_AFF;
                params.sq_thread_cpu = IoPolicy::sqThreadCpu;
            }

            int result = io_uring_queue_init_params (IoPolicy::sqEntries, &_ring, &params);
            if (result < 0)
            {
                if constexpr (!has_spin_v<IoPolicy>)
                {
                    ::close (_notifier.handle ());
                }
                throw std::system_error (-result, std::system_category (),
                                         "io_uring_queue_init failed");  // LCOV_EXCL_LINE
            }

            if constexpr (has_fixed_buffer_v<IoPolicy>)
            {
                if (_fixedBuffer.attach (&_ring) == -1)
                {
                    // LCOV_EXCL_START
                    io_uring_queue_exit (&_ring);
                    if constexpr (!has_spin_v<IoPolicy>)
                    {
                        ::close (_notifier.handle ());
                    }
                    throw std::system_error (lastError, "io_uring_register_buffers failed");
                    // LCOV_EXCL_STOP
                }
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        UringIoBackend (const UringIoBackend& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        UringIoBackend (UringIoBackend&& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        UringIoBackend& operator= (const UringIoBackend& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        UringIoBackend& operator= (UringIoBackend&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~UringIoBackend () noexcept
        {
            _bufferRings.clear ();

            if constexpr (has_fixed_buffer_v<IoPolicy>)
            {
                _fixedBuffer.detach ();
            }

            io_uring_queue_exit (&_ring);

            if constexpr (!has_spin_v<IoPolicy>)
            {
                ::close (_notifier.handle ());
            }
        }

        /**
         * @brief prepare the backend for the event loop.
         */
        void start () noexcept
        {
            io_uring_register_ring_fd (&_ring);

            if constexpr (!has_spin_v<IoPolicy>)
            {
                _rearm = true;
                submit (_wakeupOp);
            }
        }

        /**
         * @brief release the backend from the event loop.
         */
        void stop () noexcept
        {
            cancelAll ();
            io_uring_unregister_ring_fd (&_ring);
        }

        /**
         * @brief submit operation.
         * @param op operation to submit.
         * @return 0 on success, -1 on failure.
         */
        int submit (IoOperation& op) noexcept
        {
            IoRingBuffer* ring = nullptr;

            if (JOIN_UNLIKELY (op.multishot && (op.code == IoOperation::Opcode::Recv)))
            {
                ring = _bufferRings.find (op.data.stream.group);

                if (JOIN_UNLIKELY (ring == nullptr))
                {
                    return -1;
                }
            }

            if (JOIN_UNLIKELY (op.multishot && (op.code == IoOperation::Opcode::RecvMsg)))
            {
                ring = _bufferRings.find (op.data.msg.group);

                if (JOIN_UNLIKELY (ring == nullptr))
                {
                    return -1;
                }

                if (JOIN_UNLIKELY ((sizeof (io_uring_recvmsg_out) + op.data.msg.namelen + op.data.msg.controllen) >=
                                   ring->size ()))
                {
                    lastError = make_error_code (Errc::InvalidParam);
                    return -1;
                }
            }

            io_uring_sqe* sqe = entry ();
            if (JOIN_UNLIKELY (sqe == nullptr))
            {
                // LCOV_EXCL_START
                lastError = std::make_error_code (std::errc::no_buffer_space);
                return -1;
                // LCOV_EXCL_STOP
            }

            if (JOIN_UNLIKELY (ring != nullptr))
            {
                if (op.code == IoOperation::Opcode::RecvMsg)
                {
                    op.data.msg.ring = ring;
                }
                else
                {
                    op.data.stream.ring = ring;
                }
                ring->bind ();
            }

            prepare (*sqe, op);
            io_uring_sqe_set_data (sqe, &op);

            ++_pending;

            return 0;
        }

        /**
         * @brief cancel operation.
         * @param op operation to cancel.
         * @return 0 on success, -1 on failure.
         */
        int cancel (IoOperation& op) noexcept
        {
            io_uring_sqe* sqe = entry ();
            if (JOIN_UNLIKELY (sqe == nullptr))
            {
                // LCOV_EXCL_START
                lastError = std::make_error_code (std::errc::no_buffer_space);
                return -1;
                // LCOV_EXCL_STOP
            }

            io_uring_prep_cancel (sqe, &op, 0);
            io_uring_sqe_set_data (sqe, nullptr);

            return 0;
        }

        /**
         * @brief cancel all in-flight operations.
         */
        void cancelAll () noexcept
        {
            _rearm = false;

            io_uring_sqe* sqe = entry ();
            if (JOIN_UNLIKELY (sqe == nullptr))
            {
                return;  // LCOV_EXCL_LINE
            }

            io_uring_prep_cancel (sqe, nullptr, IORING_ASYNC_CANCEL_ANY);
            io_uring_sqe_set_data (sqe, nullptr);
            io_uring_submit (&_ring);
        }

        /**
         * @brief flush pending submissions to the kernel.
         * @return 0 on success, -1 on failure.
         */
        int flush () noexcept
        {
            if (_completing)
            {
                return 0;
            }

            int result = io_uring_submit (&_ring);
            if (JOIN_UNLIKELY (result < 0))
            {
                // LCOV_EXCL_START
                lastError = std::error_code (-result, std::system_category ());
                return -1;
                // LCOV_EXCL_STOP
            }

            return 0;
        }

        /**
         * @brief detach a descriptor and cancel its pending operations.
         * @param descriptor descriptor to detach, before closing its handle.
         * @return 0 on success, -1 on failure.
         */
        int detach (IoDescriptor& descriptor) noexcept
        {
            io_uring_sqe* sqe = entry ();
            if (JOIN_UNLIKELY (sqe == nullptr))
            {
                // LCOV_EXCL_START
                lastError = std::make_error_code (std::errc::no_buffer_space);
                return -1;
                // LCOV_EXCL_STOP
            }

            io_uring_prep_cancel_fd (sqe, descriptor.handle (), IORING_ASYNC_CANCEL_ALL);
            io_uring_sqe_set_data (sqe, nullptr);

            int result = io_uring_submit (&_ring);
            if (JOIN_UNLIKELY (result < 0))
            {
                // LCOV_EXCL_START
                lastError = std::error_code (-result, std::system_category ());
                return -1;
                // LCOV_EXCL_STOP
            }

            return 0;
        }

        /**
         * @brief dispatch the completed operations without waiting.
         * @param handler handler called with operation and result.
         * @return number of completions.
         */
        template <typename Handler>
        int poll (Handler&& handler) noexcept
        {
            return complete (std::forward<Handler> (handler));
        }

        /**
         * @brief wait for a completion, then dispatch the completed operations.
         * @param timeout wait timeout, nullptr to wait indefinitely.
         * @param handler handler called with operation and result.
         * @return number of completions.
         */
        template <typename Handler>
        int wait (const timespec* timeout, Handler&& handler) noexcept
        {
            if (timeout == nullptr)
            {
                io_uring_submit_and_wait (&_ring, 1);
            }
            else
            {
                io_uring_cqe* cqe = nullptr;
                __kernel_timespec ts{.tv_sec = timeout->tv_sec, .tv_nsec = timeout->tv_nsec};
                io_uring_submit_and_wait_timeout (&_ring, &cqe, 1, &ts, nullptr);
            }

            return complete (std::forward<Handler> (handler));
        }

        /**
         * @brief reap completed operations.
         * @param handler handler called with operation and result.
         * @return number of completions reaped.
         */
        template <typename Handler>
        int complete (Handler&& handler) noexcept
        {
            if constexpr (has_sqpoll_v<IoPolicy>)
            {
                io_uring_submit (&_ring);
            }

            io_uring_cqe* cqe = nullptr;
            int count = 0;

            _completing = true;

            while ((count < _batch) && (io_uring_peek_cqe (&_ring, &cqe) == 0))
            {
                IoOperation* op = static_cast<IoOperation*> (io_uring_cqe_get_data (cqe));
                int result = cqe->res;
                uint32_t flags = cqe->flags;

                io_uring_cqe_seen (&_ring, cqe);
                ++count;

                if (op == nullptr)
                {
                    continue;
                }

                if (JOIN_UNLIKELY ((op->code == IoOperation::Opcode::SendZc) ||
                                   (op->code == IoOperation::Opcode::SendMsgZc)))
                {
                    if ((flags & IORING_CQE_F_MORE) != 0)
                    {
                        op->result = result;
                        continue;
                    }

                    if ((flags & IORING_CQE_F_NOTIF) != 0)
                    {
                        result = op->result;
                    }
                }

                IoRingBuffer* ring = nullptr;
                uint16_t bid = 0;

                if (JOIN_UNLIKELY (op->multishot && (op->code == IoOperation::Opcode::Recv)))
                {
                    ring = op->data.stream.ring;
                    bid = static_cast<uint16_t> (flags >> IORING_CQE_BUFFER_SHIFT);

                    if ((flags & IORING_CQE_F_BUFFER) != 0)
                    {
                        op->data.stream.buf = ring->get (bid);
                    }
                }

                if (JOIN_UNLIKELY (op->multishot && (op->code == IoOperation::Opcode::RecvMsg)))
                {
                    ring = op->data.msg.ring;
                    bid = static_cast<uint16_t> (flags >> IORING_CQE_BUFFER_SHIFT);

                    if ((flags & IORING_CQE_F_BUFFER) != 0)
                    {
                        result = output (*op, ring->get (bid), result);
                    }
                }

                op->more = (flags & IORING_CQE_F_MORE) != 0;

                bool more = op->more;

                if (!more)
                {
                    --_pending;
                }

                if (JOIN_UNLIKELY (op == &_wakeupOp))
                {
                    if (_rearm)
                    {
                        submit (_wakeupOp);
                    }

                    continue;
                }

                handler (*op, result);

                if (JOIN_UNLIKELY (ring != nullptr))
                {
                    if ((flags & IORING_CQE_F_BUFFER) != 0)
                    {
                        ring->recycle (bid);
                    }

                    if (!more)
                    {
                        ring->unbind ();
                    }
                }
            }

            _completing = false;

            if (io_uring_sq_ready (&_ring) != 0)
            {
                io_uring_submit (&_ring);
            }

            return count;
        }

        /**
         * @brief wake the event loop up.
         * @return 0 on success, -1 on failure.
         */
        int notify () noexcept
        {
            if constexpr (has_spin_v<IoPolicy>)
            {
                return 0;
            }

            uint64_t value = 1;
            return (::write (_notifier.handle (), &value, sizeof (uint64_t)) == -1) ? -1 : 0;
        }

        /**
         * @brief check if operations are in flight or waiting for completion.
         * @return true if operations are in flight or waiting for completion.
         */
        bool pending () const noexcept
        {
            return _pending != 0;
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
         * @brief get a submission queue entry.
         * @return submission queue entry, nullptr if the queue is full.
         */
        io_uring_sqe* entry () noexcept
        {
            io_uring_sqe* sqe = io_uring_get_sqe (&_ring);
            if (JOIN_UNLIKELY (sqe == nullptr))
            {
                io_uring_submit (&_ring);
                if constexpr (has_sqpoll_v<IoPolicy>)
                {
                    Backoff backoff;
                    while (io_uring_sq_space_left (&_ring) == 0)
                    {
                        backoff ();
                    }
                }
                sqe = io_uring_get_sqe (&_ring);
            }

            return sqe;
        }

        /**
         * @brief prepare submission queue entry.
         * @param sqe submission queue entry to fill.
         * @param op operation to prepare.
         */
        void prepare (io_uring_sqe& sqe, IoOperation& op) noexcept
        {
            int fd = op.descriptor->handle ();

            switch (op.code)
            {
                case IoOperation::Opcode::Poll:
                    if (op.multishot)
                    {
                        io_uring_prep_poll_multishot (&sqe, fd, op.data.poll.events);
                        break;
                    }
                    io_uring_prep_poll_add (&sqe, fd, op.data.poll.events);
                    break;

                case IoOperation::Opcode::Accept:
                    if (op.multishot)
                    {
                        io_uring_prep_multishot_accept (&sqe, fd, op.data.accept.addr, op.data.accept.addrlen,
                                                        op.flags);
                        break;
                    }
                    io_uring_prep_accept (&sqe, fd, op.data.accept.addr, op.data.accept.addrlen, op.flags);
                    break;

                case IoOperation::Opcode::Connect:
                    io_uring_prep_connect (&sqe, fd, op.data.connect.addr, op.data.connect.addrlen);
                    break;

                case IoOperation::Opcode::Read:
                    if constexpr (has_fixed_buffer_v<IoPolicy>)
                    {
                        if (_fixedBuffer.owns (op.data.rw.buf, op.data.rw.len))
                        {
                            io_uring_prep_read_fixed (&sqe, fd, op.data.rw.buf, op.data.rw.len,
                                                      static_cast<uint64_t> (op.data.rw.offset), 0);
                            break;
                        }
                    }
                    io_uring_prep_read (&sqe, fd, op.data.rw.buf, op.data.rw.len,
                                        static_cast<uint64_t> (op.data.rw.offset));
                    break;

                case IoOperation::Opcode::Write:
                    if constexpr (has_fixed_buffer_v<IoPolicy>)
                    {
                        if (_fixedBuffer.owns (op.data.rw.buf, op.data.rw.len))
                        {
                            io_uring_prep_write_fixed (&sqe, fd, op.data.rw.buf, op.data.rw.len,
                                                       static_cast<uint64_t> (op.data.rw.offset), 0);
                            break;
                        }
                    }
                    io_uring_prep_write (&sqe, fd, op.data.rw.buf, op.data.rw.len,
                                         static_cast<uint64_t> (op.data.rw.offset));
                    break;

                case IoOperation::Opcode::Fsync:
                    static_assert (IORING_FSYNC_DATASYNC == 1, "fsync flags must map to the data only flag");
                    io_uring_prep_fsync (&sqe, fd, static_cast<uint32_t> (op.flags));
                    break;

                case IoOperation::Opcode::RecvMsg:
                    if (op.multishot)
                    {
                        op.data.msg.msg->msg_namelen = op.data.msg.namelen;
                        op.data.msg.msg->msg_controllen = op.data.msg.controllen;
                        op.data.msg.msg->msg_iovlen = 0;
                        io_uring_prep_recvmsg_multishot (&sqe, fd, op.data.msg.msg, op.flags);
                        sqe.flags |= IOSQE_BUFFER_SELECT;
                        sqe.buf_group = op.data.msg.group;
                        break;
                    }
                    io_uring_prep_recvmsg (&sqe, fd, op.data.msg.msg, op.flags);
                    break;

                case IoOperation::Opcode::SendMsg:
                    io_uring_prep_sendmsg (&sqe, fd, op.data.msg.msg, op.flags);
                    break;

                case IoOperation::Opcode::SendMsgZc:
                    io_uring_prep_sendmsg_zc (&sqe, fd, op.data.msg.msg, op.flags);
                    break;

                case IoOperation::Opcode::Recv:
                    if (op.multishot)
                    {
                        io_uring_prep_recv_multishot (&sqe, fd, nullptr, 0, op.flags);
                        sqe.flags |= IOSQE_BUFFER_SELECT;
                        sqe.buf_group = op.data.stream.group;
                        break;
                    }
                    io_uring_prep_recv (&sqe, fd, op.data.stream.buf, op.data.stream.len, op.flags);
                    break;

                case IoOperation::Opcode::Send:
                    io_uring_prep_send (&sqe, fd, op.data.stream.buf, op.data.stream.len, op.flags);
                    break;

                case IoOperation::Opcode::SendZc:
                    if constexpr (has_fixed_buffer_v<IoPolicy>)
                    {
                        if (_fixedBuffer.owns (op.data.stream.buf, op.data.stream.len))
                        {
                            io_uring_prep_send_zc_fixed (&sqe, fd, op.data.stream.buf, op.data.stream.len, op.flags, 0,
                                                         0);
                            break;
                        }
                    }
                    io_uring_prep_send_zc (&sqe, fd, op.data.stream.buf, op.data.stream.len, op.flags, 0);
                    break;
            }

            if (JOIN_UNLIKELY (op.linked))
            {
                sqe.flags |= IOSQE_IO_LINK;

                switch (op.code)
                {
                    case IoOperation::Opcode::SendMsg:
                    case IoOperation::Opcode::SendMsgZc:
                    case IoOperation::Opcode::Send:
                    case IoOperation::Opcode::SendZc:
                        sqe.msg_flags |= MSG_WAITALL;
                        break;

                    default:
                        break;
                }
            }
        }

        /**
         * @brief fill the message header from a multishot receive buffer.
         * @param op operation.
         * @param buf selected buffer.
         * @param result completion result.
         * @return payload length, or -EFAULT if the buffer is invalid.
         */
        static int output (IoOperation& op, void* buf, int result) noexcept
        {
            msghdr reserved = {};
            reserved.msg_namelen = op.data.msg.namelen;
            reserved.msg_controllen = op.data.msg.controllen;

            io_uring_recvmsg_out* out = io_uring_recvmsg_validate (buf, result, &reserved);
            if (JOIN_UNLIKELY (out == nullptr))
            {
                return -EFAULT;  // LCOV_EXCL_LINE
            }

            uint32_t payloadlen = io_uring_recvmsg_payload_length (out, result, &reserved);

            op.data.msg.msg->msg_name = io_uring_recvmsg_name (out);
            op.data.msg.msg->msg_namelen = out->namelen;
            op.data.msg.msg->msg_control = io_uring_recvmsg_cmsg_firsthdr (out, &reserved);
            op.data.msg.msg->msg_controllen = out->controllen;
            op.data.msg.msg->msg_iov->iov_base = io_uring_recvmsg_payload (out, &reserved);
            op.data.msg.msg->msg_iov->iov_len = payloadlen;
            op.data.msg.msg->msg_iovlen = 1;
            op.data.msg.msg->msg_flags = static_cast<int> (out->flags);

            return static_cast<int> (payloadlen);
        }

        /// maximum number of completions reaped per call.
        static constexpr int _batch = 64;

        /// registered I/O buffers.
        [[no_unique_address]] FixedBuffer _fixedBuffer;

        /// io_uring instance.
        io_uring _ring{};

        /// in-flight operations.
        uint32_t _pending = 0;

        /// provided buffer rings by group id.
        IoRingBuffers _bufferRings{&_ring};

        /// wake up notification descriptor.
        IoDescriptor _notifier;

        /// wake up read operation.
        IoOperation _wakeupOp;

        /// wake up read buffer.
        uint64_t _wakeupBuf = 0;

        /// re-arm the wake up read on completion.
        bool _rearm = false;

        /// true while completions are dispatched, flush is then deferred to the end of the batch.
        bool _completing = false;
    };
}

#endif
