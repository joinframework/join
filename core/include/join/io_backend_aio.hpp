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

#ifndef JOIN_CORE_IO_BACKEND_AIO_HPP
#define JOIN_CORE_IO_BACKEND_AIO_HPP

// libjoin.
#include <join/io_descriptor.hpp>
#include <join/io_operation.hpp>
#include <join/utils.hpp>
#include <join/error.hpp>

// C++.
#include <system_error>

// C.
#include <linux/aio_abi.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <cstdint>
#include <cerrno>
#include <ctime>

namespace join
{
    /**
     * @brief linux asynchronous I/O backend.
     */
    template <typename IoPolicy>
    class AioBackend final
    {
    public:
        /**
         * @brief create instance.
         * @throw std::system_error if setup fails.
         */
        AioBackend ()
        : _notifier (::eventfd (0, EFD_NONBLOCK | EFD_CLOEXEC))
        {
            if (_notifier == -1)
            {
                throw std::system_error (errno, std::system_category (), "eventfd failed");  // LCOV_EXCL_LINE
            }

            if (::syscall (SYS_io_setup, IoPolicy::sqEntries, &_aio) == -1)
            {
                // LCOV_EXCL_START
                int err = errno;
                ::close (_notifier);
                throw std::system_error (err, std::system_category (), "io_setup failed");
                // LCOV_EXCL_STOP
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        AioBackend (const AioBackend& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        AioBackend (AioBackend&& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        AioBackend& operator= (const AioBackend& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        AioBackend& operator= (AioBackend&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~AioBackend () noexcept
        {
            ::syscall (SYS_io_destroy, _aio);
            ::close (_notifier);
        }

        /**
         * @brief submit operation.
         * @param op operation to submit.
         * @return 0 on success, -1 on failure.
         */
        int submit (IoOperation& op) noexcept
        {
            iocb entry = {};
            prepare (entry, op);

            iocb* list[1] = {&entry};

            if (JOIN_UNLIKELY (::syscall (SYS_io_submit, _aio, 1, list) != 1))
            {
                lastError = std::error_code (errno, std::system_category ());
                return -1;
            }

            ++_pending;

            return 0;
        }

        /**
         * @brief reap completed operations.
         * @param visit visitor called with operation and result.
         */
        template <typename Visitor>
        void reap (Visitor&& visit) noexcept
        {
            uint64_t value;
            [[maybe_unused]] ssize_t nread = ::read (_notifier, &value, sizeof (value));

            io_event events[_batch];
            timespec timeout = {};
            long n;

            do
            {
                n = ::syscall (SYS_io_getevents, _aio, 0, _batch, events, &timeout);

                for (long i = 0; i < n; ++i)
                {
                    --_pending;
                    visit (*reinterpret_cast<IoOperation*> (events[i].data), static_cast<int> (events[i].res));
                }
            }
            while (n == _batch);
        }

        /**
         * @brief check if operations are in flight.
         * @return true if operations are in flight.
         */
        bool pending () const noexcept
        {
            return _pending != 0;
        }

        /**
         * @brief get completion notification descriptor.
         * @return completion notification descriptor.
         */
        int handle () const noexcept
        {
            return _notifier;
        }

    private:
        /**
         * @brief prepare asynchronous I/O control block.
         * @param entry control block to fill.
         * @param op operation to prepare.
         */
        void prepare (iocb& entry, IoOperation& op) noexcept
        {
            switch (op.code)
            {
                case IoOperation::Opcode::Poll:
                    entry.aio_lio_opcode = IOCB_CMD_POLL;
                    entry.aio_buf = op.data.poll.events;
                    break;

                case IoOperation::Opcode::Read:
                    entry.aio_lio_opcode = IOCB_CMD_PREAD;
                    entry.aio_buf = reinterpret_cast<uint64_t> (op.data.rw.buf);
                    entry.aio_nbytes = op.data.rw.len;
                    entry.aio_offset = op.data.rw.offset;
                    break;

                case IoOperation::Opcode::Write:
                    entry.aio_lio_opcode = IOCB_CMD_PWRITE;
                    entry.aio_buf = reinterpret_cast<uint64_t> (op.data.rw.buf);
                    entry.aio_nbytes = op.data.rw.len;
                    entry.aio_offset = op.data.rw.offset;
                    break;

                case IoOperation::Opcode::Fsync:
                    entry.aio_lio_opcode = (op.flags != 0) ? IOCB_CMD_FDSYNC : IOCB_CMD_FSYNC;
                    break;

                default:
                    entry.aio_lio_opcode = IOCB_CMD_NOOP;
                    break;
            }

            entry.aio_data = reinterpret_cast<uint64_t> (&op);
            entry.aio_fildes = static_cast<uint32_t> (op.descriptor->handle ());
            entry.aio_flags = IOCB_FLAG_RESFD;
            entry.aio_resfd = static_cast<uint32_t> (_notifier);
        }

        /// maximum number of completions reaped per call.
        static constexpr long _batch = 64;

        /// asynchronous I/O context.
        aio_context_t _aio = 0;

        /// completion notification descriptor.
        int _notifier = -1;

        /// in-flight operations.
        uint32_t _pending = 0;
    };
}

#endif
