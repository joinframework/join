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


#ifndef JOIN_CORE_ASYNC_FILE_HPP
#define JOIN_CORE_ASYNC_FILE_HPP

// libjoin.
#include <join/async_operation.hpp>
#include <join/io_descriptor.hpp>
#include <join/file.hpp>
#include <join/proactor.hpp>
#include <join/memory.hpp>
#include <join/error.hpp>
#include <join/backoff.hpp>
#include <join/utils.hpp>

// C++.
#include <system_error>
#include <atomic>
#include <limits>
#include <memory>
#include <new>

// C.
#ifndef JOIN_HAS_IO_URING
#include <linux/aio_abi.h>
#include <sys/syscall.h>
#include <sys/eventfd.h>
#include <poll.h>
#include <ctime>
#endif
#include <sys/types.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>

namespace join
{
    /**
     * @brief basic asynchronous file class.
     */
    template <class ProactorType = Proactor, class Allocator = LocalMem::SlabAllocator<16, 128>>
    class BasicAsyncFile final : public CompletionHandler
    {
    public:
        using ReadHandler = AsyncFileRead::Read;
        using WriteHandler = AsyncFileWrite::Write;
        using FsyncHandler = AsyncFileFsync::Fsync;

        static_assert (Allocator::pools == 1, "the operations allocator needs a single pool");
        static_assert (AsyncFileOp::maxSize <= Allocator::size, "operation larger than an allocator slot");

        /**
         * @brief create instance.
         * @param proactor proactor driving the operations.
         * @throw std::system_error if mmap fails.
         * @throw std::bad_alloc if the allocator cannot be created.
         */
        explicit BasicAsyncFile (ProactorType& proactor = ProactorThread::proactor ())
        : _proactor (&proactor)
        , _allocator (new Allocator ())
        , _owner (true)
        {
        }

        /**
         * @brief create instance opening the given file.
         * @param path file path.
         * @param flags open flags.
         * @param mode file mode if created.
         * @param proactor proactor driving the operations.
         * @throw std::system_error if mmap fails.
         * @throw std::bad_alloc if the allocator cannot be created.
         */
        BasicAsyncFile (const char* path, int flags = O_RDWR | O_CLOEXEC, mode_t mode = 0644,
                        ProactorType& proactor = ProactorThread::proactor ())
        : BasicAsyncFile (proactor)
        {
            open (path, flags, mode);
        }

        /**
         * @brief create instance adopting an already opened file.
         * @param fd file descriptor to adopt.
         * @param proactor proactor driving the operations.
         * @throw std::system_error if mmap fails.
         * @throw std::bad_alloc if the allocator cannot be created.
         */
        explicit BasicAsyncFile (int fd, ProactorType& proactor = ProactorThread::proactor ())
        : _proactor (&proactor)
        , _file (fd)
        , _descriptor (fd)
        , _allocator (new Allocator ())
        , _owner (true)
        {
#ifndef JOIN_HAS_IO_URING
            // LCOV_EXCL_START
            if ((fd != -1) && (setup () == -1))
            {
                close ();
            }
            // LCOV_EXCL_STOP
#endif
        }

        /**
         * @brief create instance with a caller allocator.
         * @param allocator caller allocator.
         * @param proactor proactor driving the operations.
         */
        explicit BasicAsyncFile (Allocator& allocator, ProactorType& proactor = ProactorThread::proactor ()) noexcept
        : _proactor (&proactor)
        , _allocator (std::addressof (allocator))
        {
        }

        /**
         * @brief create instance opening the given file with a caller allocator.
         * @param path file path.
         * @param allocator caller allocator.
         * @param flags open flags.
         * @param mode file mode if created.
         * @param proactor proactor driving the operations.
         */
        BasicAsyncFile (const char* path, Allocator& allocator, int flags = O_RDWR | O_CLOEXEC, mode_t mode = 0644,
                        ProactorType& proactor = ProactorThread::proactor ()) noexcept
        : BasicAsyncFile (allocator, proactor)
        {
            open (path, flags, mode);
        }

        /**
         * @brief create instance adopting an already opened file with a caller allocator.
         * @param fd file descriptor to adopt.
         * @param allocator caller allocator.
         * @param proactor proactor driving the operations.
         */
        BasicAsyncFile (int fd, Allocator& allocator, ProactorType& proactor = ProactorThread::proactor ()) noexcept
        : _proactor (&proactor)
        , _file (fd)
        , _descriptor (fd)
        , _allocator (std::addressof (allocator))
        {
#ifndef JOIN_HAS_IO_URING
            // LCOV_EXCL_START
            if ((fd != -1) && (setup () == -1))
            {
                close ();
            }
            // LCOV_EXCL_STOP
#endif
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        BasicAsyncFile (const BasicAsyncFile& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        BasicAsyncFile& operator= (const BasicAsyncFile& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        BasicAsyncFile (BasicAsyncFile&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        BasicAsyncFile& operator= (BasicAsyncFile&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~BasicAsyncFile ()
        {
            close ();

            if (_owner)
            {
                delete _allocator;
            }
        }

        /**
         * @brief open the given file.
         * @param path file path.
         * @param flags open flags.
         * @param mode file mode if created.
         * @return 0 on success, -1 on failure.
         */
        int open (const char* path, int flags = O_RDWR | O_CLOEXEC, mode_t mode = 0644) noexcept
        {
            if (_file.open (path, flags, mode) == -1)
            {
                return -1;
            }

            _descriptor.handle (_file.handle ());

#ifndef JOIN_HAS_IO_URING
            if (setup () == -1)
            {
                // LCOV_EXCL_START
                close ();
                return -1;
                // LCOV_EXCL_STOP
            }
#endif

            return 0;
        }

        /**
         * @brief close the file.
         */
        void close () noexcept
        {
            bool pending = false;
            typename ProactorType::InvokeHandler fn = [this, &pending] () {
#ifndef JOIN_HAS_IO_URING
                if ((_context != 0) && (_pending.load (std::memory_order_relaxed) != 0))
                {
                    reap ();
                }
#endif
                pending = _pending.load (std::memory_order_relaxed) != 0;
#ifndef JOIN_HAS_IO_URING
                if (!pending && (_context != 0))
                {
                    if (_wait.state.load (std::memory_order_acquire) == IoOperation::State::Submitted)
                    {
                        _proactor->cancel (_wait, true, true);
                    }

                    IoOperation::State state = _wait.state.load (std::memory_order_acquire);
                    pending = (state == IoOperation::State::Submitted) || (state == IoOperation::State::Busy);
                }
#endif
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
            while (!_proactor->isProactorThread () && pending);

#ifndef JOIN_HAS_IO_URING
            teardown ();
#endif

            _file.close ();
            _descriptor.handle (-1);
        }

        /**
         * @brief start an asynchronous read at the given offset.
         * @param handler handler invoked on completion.
         * @param data buffer used to store the data read, valid until the handler is invoked.
         * @param maxSize maximum number of bytes to read.
         * @param offset file offset.
         * @param flush flush the submission queue.
         * @return 0 on success, -1 on failure.
         */
        int asyncRead (ReadHandler handler, char* data, size_t maxSize, uint64_t offset = 0, bool flush = true) noexcept
        {
            if (JOIN_UNLIKELY (!opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            if (JOIN_UNLIKELY (maxSize > std::numeric_limits<uint32_t>::max ()))
            {
                lastError = std::make_error_code (std::errc::message_size);
                return -1;
            }

            AsyncFileRead* read = allocateOperation<AsyncFileRead> ();
            if (JOIN_UNLIKELY (read == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            read->readHandler = std::move (handler);
            read->op = IoOperation::makeRead (_descriptor, data, maxSize, this, false, static_cast<int64_t> (offset));
            read->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            if (JOIN_UNLIKELY (submitOperation (read->op, flush) == -1))
            {
                // LCOV_EXCL_START
                releaseOperation (read);
                return -1;
                // LCOV_EXCL_STOP
            }

            return 0;
        }

        /**
         * @brief start an asynchronous write at the given offset.
         * @param handler handler invoked on completion.
         * @param data data buffer to write, valid until the handler is invoked.
         * @param size number of bytes to write.
         * @param offset file offset.
         * @param flush flush the submission queue.
         * @return 0 on success, -1 on failure.
         */
        int asyncWrite (WriteHandler handler, const char* data, size_t size, uint64_t offset = 0,
                        bool flush = true) noexcept
        {
            if (JOIN_UNLIKELY (!opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            if (JOIN_UNLIKELY (size > std::numeric_limits<uint32_t>::max ()))
            {
                lastError = std::make_error_code (std::errc::message_size);
                return -1;
            }

            AsyncFileWrite* write = allocateOperation<AsyncFileWrite> ();
            if (JOIN_UNLIKELY (write == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            write->writeHandler = std::move (handler);
            write->op = IoOperation::makeWrite (_descriptor, data, size, this, false, static_cast<int64_t> (offset));
            write->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            if (JOIN_UNLIKELY (submitOperation (write->op, flush) == -1))
            {
                // LCOV_EXCL_START
                releaseOperation (write);
                return -1;
                // LCOV_EXCL_STOP
            }

            return 0;
        }

        /**
         * @brief start an asynchronous synchronization of the completed writes.
         * @param handler handler invoked on completion.
         * @param dataOnly synchronize data only, as fdatasync.
         * @param flush flush the submission queue.
         * @return 0 on success, -1 on failure.
         */
        int asyncFsync (FsyncHandler handler, bool dataOnly = false, bool flush = true) noexcept
        {
            if (JOIN_UNLIKELY (!opened ()))
            {
                lastError = make_error_code (Errc::OperationFailed);
                return -1;
            }

            AsyncFileFsync* fsync = allocateOperation<AsyncFileFsync> ();
            if (JOIN_UNLIKELY (fsync == nullptr))
            {
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
            }

            fsync->fsyncHandler = std::move (handler);
            fsync->op = IoOperation::makeFsync (_descriptor, dataOnly, this);
            fsync->op.state.store (IoOperation::State::Submitted, std::memory_order_release);

            if (JOIN_UNLIKELY (submitOperation (fsync->op, flush) == -1))
            {
                // LCOV_EXCL_START
                releaseOperation (fsync);
                return -1;
                // LCOV_EXCL_STOP
            }

            return 0;
        }

        /**
         * @brief check if the file is opened.
         * @return true if opened, false otherwise.
         */
        bool opened () const noexcept
        {
            return _file.opened ();
        }

        /**
         * @brief get file native handle.
         * @return file native handle.
         */
        int handle () const noexcept
        {
            return _file.handle ();
        }

    private:
        /**
         * @brief submit an operation to the backend.
         * @param op operation to submit.
         * @param flush flush the submission queue.
         * @return 0 on success, -1 on failure.
         */
        int submitOperation (IoOperation& op, [[maybe_unused]] bool flush) noexcept
        {
#ifdef JOIN_HAS_IO_URING
            return _proactor->submit (op, flush, false);
#else
            IoOperation::State expected = IoOperation::State::Idle;
            if (JOIN_UNLIKELY (_wait.state.load (std::memory_order_acquire) == IoOperation::State::Idle) &&
                _wait.state.compare_exchange_strong (expected, IoOperation::State::Submitted, std::memory_order_acquire,
                                                     std::memory_order_relaxed) &&
                (_proactor->submit (_wait, true, false) == -1))
            {
                // LCOV_EXCL_START
                _wait.state.store (IoOperation::State::Idle, std::memory_order_release);
                return -1;
                // LCOV_EXCL_STOP
            }

            iocb cb = {};
            cb.aio_data = reinterpret_cast<uint64_t> (&op);
            cb.aio_fildes = static_cast<uint32_t> (_descriptor.handle ());
            cb.aio_flags = IOCB_FLAG_RESFD;
            cb.aio_resfd = static_cast<uint32_t> (_notifier.handle ());

            IoOperation::Opcode opcode = static_cast<IoOperation::Opcode> (op.code);

            if ((opcode == IoOperation::Opcode::Read) || (opcode == IoOperation::Opcode::Write))
            {
                cb.aio_buf = reinterpret_cast<uint64_t> (op.data.rw.buf);
                cb.aio_nbytes = op.data.rw.len;
                cb.aio_offset = op.data.rw.offset;
            }

            if (opcode == IoOperation::Opcode::Read)
            {
                cb.aio_lio_opcode = IOCB_CMD_PREAD;
            }
            else if (opcode == IoOperation::Opcode::Write)
            {
                cb.aio_lio_opcode = IOCB_CMD_PWRITE;
            }
            else if (op.flags != 0)
            {
                cb.aio_lio_opcode = IOCB_CMD_FDSYNC;
            }
            else
            {
                cb.aio_lio_opcode = IOCB_CMD_FSYNC;
            }

            iocb* list[1] = {&cb};

            JOIN_TSAN_RELEASE (&op);
            if (JOIN_UNLIKELY (::syscall (SYS_io_submit, _context, 1, list) != 1))
            {
                op.flags = errno;
                op.next = _failed.load (std::memory_order_relaxed);
                while (
                    !_failed.compare_exchange_weak (op.next, &op, std::memory_order_release, std::memory_order_relaxed))
                {
                }

                uint64_t one = 1;
                [[maybe_unused]] ssize_t nwritten = ::write (_notifier.handle (), &one, sizeof (one));
            }

            return 0;
#endif
        }

        /**
         * @brief invoke the read completion handler.
         * @param read completed read operation.
         * @param code error code reported by the kernel.
         * @param size number of bytes read.
         */
        void completeRead (AsyncFileRead* read, const std::error_code& code, size_t size) noexcept
        {
            ReadHandler handler = std::move (read->readHandler);

            releaseOperation (read);

            if (JOIN_LIKELY (handler))
            {
                handler (code, size);
            }
        }

        /**
         * @brief invoke the write completion handler.
         * @param write completed write operation.
         * @param code error code reported by the kernel.
         * @param size number of bytes written.
         */
        void completeWrite (AsyncFileWrite* write, const std::error_code& code, size_t size) noexcept
        {
            WriteHandler handler = std::move (write->writeHandler);

            releaseOperation (write);

            if (JOIN_LIKELY (handler))
            {
                handler (code, size);
            }
        }

        /**
         * @brief invoke the fsync completion handler.
         * @param fsync completed fsync operation.
         * @param code error code reported by the kernel.
         */
        void completeFsync (AsyncFileFsync* fsync, const std::error_code& code) noexcept
        {
            FsyncHandler handler = std::move (fsync->fsyncHandler);

            releaseOperation (fsync);

            if (JOIN_LIKELY (handler))
            {
                handler (code);
            }
        }

        /**
         * @brief invoke the completion handler of the given operation, then release it.
         * @param op completed operation.
         * @param code error code reported by the kernel.
         * @param size number of bytes transferred.
         */
        void dispatch (IoOperation& op, const std::error_code& code, size_t size) noexcept
        {
            IoOperation::Opcode opcode = static_cast<IoOperation::Opcode> (op.code);

            if (opcode == IoOperation::Opcode::Read)
            {
                completeRead (reinterpret_cast<AsyncFileRead*> (&op), code, size);
            }
            else if (opcode == IoOperation::Opcode::Write)
            {
                completeWrite (reinterpret_cast<AsyncFileWrite*> (&op), code, size);
            }
            else
            {
                completeFsync (reinterpret_cast<AsyncFileFsync*> (&op), code);
            }
        }

        /**
         * @brief method called when an operation completes.
         * @param op completed operation.
         * @param result number of bytes transferred, or negative errno.
         */
        void onComplete (IoOperation& op, int result) noexcept override
        {
#ifndef JOIN_HAS_IO_URING
            if (&op == &_wait)
            {
                reap ();

                // LCOV_EXCL_START
                if (!op.more)
                {
                    _wait.state.store (IoOperation::State::Idle, std::memory_order_release);
                }
                // LCOV_EXCL_STOP

                return;
            }
#endif

            std::error_code code;
            size_t size = 0;

            if (result < 0)
            {
                code = std::error_code (-result, std::generic_category ());
            }
            else
            {
                size = static_cast<size_t> (result);
            }

            dispatch (op, code, size);
        }

        /**
         * @brief method called when an operation is cancelled.
         * @param op cancelled operation.
         * @param result negative errno.
         */
        void onCancel (IoOperation& op, int result) noexcept override
        {
#ifndef JOIN_HAS_IO_URING
            if (&op == &_wait)
            {
                _wait.state.store (IoOperation::State::Idle, std::memory_order_release);
                return;
            }
#endif

            dispatch (op, std::error_code (-result, std::generic_category ()), 0);  // LCOV_EXCL_LINE
        }

#ifndef JOIN_HAS_IO_URING
        /**
         * @brief create the asynchronous I/O context and arm the completion notification.
         * @return 0 on success, -1 on failure.
         */
        int setup () noexcept
        {
            int fd = ::eventfd (0, EFD_NONBLOCK | EFD_CLOEXEC);
            if (fd == -1)
            {
                // LCOV_EXCL_START
                lastError = std::error_code (errno, std::generic_category ());
                return -1;
                // LCOV_EXCL_STOP
            }

            _notifier.handle (fd);

            if (::syscall (SYS_io_setup, Allocator::count, &_context) == -1)
            {
                // LCOV_EXCL_START
                lastError = std::error_code (errno, std::generic_category ());
                return -1;
                // LCOV_EXCL_STOP
            }

            _wait = IoOperation::makePollMulti (_notifier, POLLIN, this);

            return 0;
        }

        /**
         * @brief destroy the asynchronous I/O context and the completion notification descriptor.
         */
        void teardown () noexcept
        {
            if (_context != 0)
            {
                ::syscall (SYS_io_destroy, _context);
                _context = 0;
            }

            if (_notifier.handle () != -1)
            {
                ::close (_notifier.handle ());
                _notifier.handle (-1);
            }
        }

        /**
         * @brief reap the completed asynchronous I/O operations.
         */
        void reap () noexcept
        {
            uint64_t count;
            [[maybe_unused]] ssize_t nread = ::read (_notifier.handle (), &count, sizeof (count));

            if (JOIN_UNLIKELY (_failed.load (std::memory_order_relaxed) != nullptr))
            {
                IoOperation* failed = _failed.exchange (nullptr, std::memory_order_acquire);
                while (failed != nullptr)
                {
                    IoOperation& op = *failed;
                    failed = op.next;
                    op.state.store (IoOperation::State::Busy, std::memory_order_release);
                    onComplete (op, -op.flags);
                }
            }

            io_event events[Allocator::count];
            timespec timeout = {};

            long n = ::syscall (SYS_io_getevents, _context, 0, Allocator::count, events, &timeout);

            for (long i = 0; i < n; ++i)
            {
                IoOperation& op = *reinterpret_cast<IoOperation*> (events[i].data);
                JOIN_TSAN_ACQUIRE (&op);
                op.state.store (IoOperation::State::Busy, std::memory_order_release);
                onComplete (op, static_cast<int> (events[i].res));
            }
        }
#endif

        /**
         * @brief allocate an operation in the allocator.
         * @return allocated operation, or nullptr if the allocator is exhausted.
         */
        template <class Op>
        Op* allocateOperation () noexcept
        {
            void* chunk = _allocator->allocate (sizeof (Op));
            if (JOIN_UNLIKELY (chunk == nullptr))
            {
                return nullptr;
            }

            _pending.fetch_add (1, std::memory_order_relaxed);

            return new (chunk) Op;
        }

        /**
         * @brief return an operation to the allocator.
         * @param operation operation to release.
         */
        template <class Op>
        void releaseOperation (Op* operation) noexcept
        {
            operation->~Op ();
            _allocator->deallocate (operation);

            _pending.fetch_sub (1, std::memory_order_relaxed);
        }

        /// proactor driving the operations.
        ProactorType* _proactor;

        /// file.
        File _file;

        /// file descriptor.
        IoDescriptor _descriptor;

#ifndef JOIN_HAS_IO_URING
        /// completion notification descriptor.
        IoDescriptor _notifier;

        /// completion notification wait.
        IoOperation _wait;

        /// asynchronous I/O context.
        aio_context_t _context = 0;

        /// operations whose submission failed.
        std::atomic<IoOperation*> _failed{nullptr};
#endif

        /// operations in flight.
        std::atomic<uint32_t> _pending{0};

        /// operations allocator.
        Allocator* _allocator = nullptr;

        /// owns the allocator.
        bool _owner = false;
    };

    /// asynchronous file.
    using AsyncFile = BasicAsyncFile<>;
}

#endif
