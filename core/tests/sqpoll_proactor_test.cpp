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

// libjoin.
#include <join/datagram_socket.hpp>
#include <join/io_descriptor.hpp>
#include <join/condition.hpp>
#include <join/proactor.hpp>
#include <join/io_policy.hpp>
#include <join/acceptor.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <system_error>
#include <thread>
#include <chrono>
#include <atomic>
#include <vector>

// C.
#include <sys/socket.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstdint>
#include <poll.h>

using namespace std::chrono_literals;

using join::Errc;
using join::Mutex;
using join::Condition;
using join::ScopedLock;
using join::Thread;
using SqpollProactor = join::BasicProactor<join::IoSqpollPolicy>;
using SqpollProactorThread = join::BasicProactorThread<join::IoSqpollPolicy>;
using join::IoOperation;
using join::IoDescriptor;
using join::CompletionHandler;
using join::Tcp;
using join::Udp;
using join::LocalMem;

/**
 * @brief policy declaring fixed buffers.
 */
struct FixedPolicy : join::IoSqpollPolicy
{
    static constexpr uint32_t fixedBufferCount = 4;
    static constexpr uint32_t fixedBufferSize = 4096;
};

using FixedProactorThread = join::BasicProactorThread<FixedPolicy>;

/**
 * @brief policy declaring an unsupported ring size.
 */
struct InvalidPolicy : join::IoSqpollPolicy
{
    static constexpr uint32_t sqEntries = 65536;
};

/**
 * @brief Class used to test SqpollProactor.
 */
class SqpollProactorTest : public CompletionHandler, public ::testing::Test
{
protected:
    /**
     * @brief Sets up the test fixture.
     */
    void SetUp () override
    {
        _op = nullptr;
        _result = 0;
        _spareResult = 0;
        _cancellations = 0;
        _completions = 0;
        _iovlen = 0;
        _namelen = 0;
        _control = nullptr;
        _flags = 0;

        ASSERT_EQ (_acceptor.create ({_host, _port}), 0) << join::lastError.message ();
        _acceptorDescriptor.handle (_acceptor.handle ());
    }

    /**
     * @brief Tears down the test fixture.
     */
    void TearDown () override
    {
        auto& proactor = SqpollProactorThread::proactor ();
        proactor.cancel (_readOp, true, true);
        proactor.cancel (_writeOp, true, true);
        proactor.cancel (_spareOp, true, true);
        proactor.cancel (_invalidOp, true, true);
        proactor.cancel (_resubmitOp, true, true);
        FixedProactorThread::proactor ().cancel (_readOp, true, true);
        FixedProactorThread::proactor ().cancel (_writeOp, true, true);

        _server.close ();
        _client.close ();
        _acceptor.close ();
    }

    /**
     * @brief method called when an operation completes.
     * @param op completed operation.
     * @param result bytes transferred or negative errno.
     */
    void onComplete (IoOperation& op, int result) override
    {
        if (_resubmits > 0)
        {
            --_resubmits;
            _resubmitted = SqpollProactorThread::proactor ().submit (op, true, true);
            _rejected = SqpollProactorThread::proactor ().submit (op, true, true);
            SqpollProactorThread::proactor ().flush (true);
        }

        if (_cancelTarget != nullptr)
        {
            IoOperation* target = _cancelTarget;
            _cancelTarget = nullptr;
            _cancelResult = _handlerProactor->cancel (*target, true, true);
        }

        if (_stopFromHandler)
        {
            _stopFromHandler = false;
            _handlerProactor->stop ();
        }

        if (_suspendFromHandler)
        {
            _suspendFromHandler = false;
            _handlerProactor->suspend (op);
        }

        if (_deleteFromHandler != nullptr)
        {
            delete _deleteFromHandler;
            _deleteFromHandler = nullptr;
        }

        {
            ScopedLock<Mutex> lock (_mut);
            if (op.more && (result > 0))
            {
                if (op.code == IoOperation::Opcode::RecvMsg)
                {
                    ::memcpy (_buf, op.data.msg.msg->msg_iov->iov_base, result);
                }
                else if (op.code == IoOperation::Opcode::Recv)
                {
                    ::memcpy (_buf, op.data.stream.buf, result);
                }
            }
            if (op.code == IoOperation::Opcode::RecvMsg)
            {
                _iovlen = op.data.msg.msg->msg_iov->iov_len;
                _namelen = op.data.msg.msg->msg_namelen;
                _control = op.data.msg.msg->msg_control;
                _flags = op.data.msg.msg->msg_flags;
            }
            if (&op == &_spareOp)
            {
                _spareResult = result;
            }
            _result = result;
            _op = &op;
            ++_completions;
            CompletionHandler::onComplete (op, result);
        }

        _cond.signal ();
    }

    /**
     * @brief method called when an operation is cancelled.
     * @param op cancelled operation.
     * @param result negative errno.
     */
    void onCancel (IoOperation& op, int result) override
    {
        if (_resubmits > 0)
        {
            --_resubmits;
            _resubmitted = SqpollProactorThread::proactor ().submit (op, true, true);
            _rejected = SqpollProactorThread::proactor ().submit (op, true, true);
            SqpollProactorThread::proactor ().flush (true);
        }

        {
            ScopedLock<Mutex> lock (_mut);
            _result = result;
            _op = &op;
            _cancelled = &op;
            ++_cancellations;
            CompletionHandler::onCancel (op, result);
        }

        _cond.signal ();
    }

    /// server acceptor.
    static Tcp::Acceptor _acceptor;

    /// client socket.
    static Tcp::Socket _client;

    /// server socket.
    static Tcp::Socket _server;

    /// acceptor descriptor.
    static IoDescriptor _acceptorDescriptor;

    /// client descriptor.
    static IoDescriptor _clientDescriptor;

    /// server descriptor.
    static IoDescriptor _serverDescriptor;

    /// invalid descriptor.
    static IoDescriptor _invalidDescriptor;

    /// datagram descriptor.
    static IoDescriptor _datagramDescriptor;

    /// pipe descriptor.
    static IoDescriptor _pipeDescriptor;

    /// memfd descriptor.
    static IoDescriptor _memDescriptor;

    /// unknown descriptor.
    static IoDescriptor _unknownDescriptor;

    /// host.
    static std::string _host;

    /// port.
    static uint16_t _port;

    /// timeout.
    static const std::chrono::milliseconds _timeout;

    /// condition variable.
    static Condition _cond;

    /// condition mutex.
    static Mutex _mut;

    /// last completed operation.
    static IoOperation* _op;

    /// read side operation submitted by the tests.
    static IoOperation _readOp;

    /// write side operation submitted by the tests.
    static IoOperation _writeOp;

    /// spare operation for the tests submitting two operations on the same handle.
    static IoOperation _spareOp;

    /// operation on an invalid handle.
    static IoOperation _invalidOp;

    /// operation resubmitted from a handler.
    static IoOperation _resubmitOp;

    /// number of resubmissions left to perform from a handler.
    static int _resubmits;

    /// result of the resubmission performed from a handler.
    static int _resubmitted;

    /// result of the rejected resubmission performed from a handler.
    static int _rejected;

    /// proactor driven from within a handler, if any.
    static SqpollProactor* _handlerProactor;

    /// operation cancelled from within a handler, if any.
    static IoOperation* _cancelTarget;

    /// result of the cancellation performed from a handler.
    static int _cancelResult;

    /// last operation reported as cancelled to the handler.
    static IoOperation* _cancelled;

    /// true to stop the proactor from within a handler.
    static bool _stopFromHandler;

    /// true to suspend the completing operation from within its own handler.
    static bool _suspendFromHandler;

    /// descriptor deleted from within a handler, if any.
    static IoDescriptor* _deleteFromHandler;

    /// last operation result.
    static int _result;

    /// result of the last completion of the spare operation.
    static int _spareResult;

    /// number of cancellations received.
    static int _cancellations;

    /// number of completions received.
    static int _completions;

    /// read buffer.
    static char _buf[256];

    /// payload length reported by the last recvmsg completion.
    static size_t _iovlen;

    /// name length reported by the last recvmsg completion.
    static socklen_t _namelen;

    /// control buffer reported by the last recvmsg completion.
    static void* _control;

    /// flags reported by the last recvmsg completion.
    static int _flags;
};

Tcp::Acceptor SqpollProactorTest::_acceptor;
Tcp::Socket SqpollProactorTest::_client (Tcp::Socket::NonBlocking);
Tcp::Socket SqpollProactorTest::_server;
IoDescriptor SqpollProactorTest::_acceptorDescriptor;
IoDescriptor SqpollProactorTest::_clientDescriptor;
IoDescriptor SqpollProactorTest::_serverDescriptor;
IoDescriptor SqpollProactorTest::_invalidDescriptor;
IoDescriptor SqpollProactorTest::_datagramDescriptor;
IoDescriptor SqpollProactorTest::_pipeDescriptor;
IoDescriptor SqpollProactorTest::_memDescriptor;
IoDescriptor SqpollProactorTest::_unknownDescriptor;
std::string SqpollProactorTest::_host = "127.0.0.1";
uint16_t SqpollProactorTest::_port = 5001;
const std::chrono::milliseconds SqpollProactorTest::_timeout{5000};
Condition SqpollProactorTest::_cond;
Mutex SqpollProactorTest::_mut;
IoOperation* SqpollProactorTest::_op = nullptr;
IoOperation SqpollProactorTest::_readOp = {};
IoOperation SqpollProactorTest::_writeOp = {};
IoOperation SqpollProactorTest::_spareOp = {};
IoOperation SqpollProactorTest::_invalidOp = {};
IoOperation SqpollProactorTest::_resubmitOp = {};
int SqpollProactorTest::_resubmits = 0;
int SqpollProactorTest::_resubmitted = 0;
int SqpollProactorTest::_rejected = 0;
SqpollProactor* SqpollProactorTest::_handlerProactor = nullptr;
IoOperation* SqpollProactorTest::_cancelTarget = nullptr;
int SqpollProactorTest::_cancelResult = 0;
IoOperation* SqpollProactorTest::_cancelled = nullptr;
bool SqpollProactorTest::_stopFromHandler = false;
bool SqpollProactorTest::_suspendFromHandler = false;
IoDescriptor* SqpollProactorTest::_deleteFromHandler = nullptr;
int SqpollProactorTest::_result = 0;
int SqpollProactorTest::_spareResult = 0;
int SqpollProactorTest::_cancellations = 0;
int SqpollProactorTest::_completions = 0;
size_t SqpollProactorTest::_iovlen = 0;
socklen_t SqpollProactorTest::_namelen = 0;
void* SqpollProactorTest::_control = nullptr;
int SqpollProactorTest::_flags = 0;
char SqpollProactorTest::_buf[256] = {};

/**
 * @brief Test create.
 */
TEST_F (SqpollProactorTest, create)
{
    ASSERT_THROW (join::BasicProactor<InvalidPolicy> (), std::system_error);
}

/**
 * @brief Test stop.
 */
TEST_F (SqpollProactorTest, stop)
{
    Thread th;
    SqpollProactor proactor;
    th = Thread ([&proactor] () {
        proactor.run ();
    });

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, _timeout, true, true), 0) << join::lastError.message ();

    int fds[2];
    ASSERT_EQ (::pipe2 (fds, O_NONBLOCK), 0) << strerror (errno);

    char chunk[4096] = {};
    while (::write (fds[1], chunk, sizeof (chunk)) > 0)
    {
    }

    _pipeDescriptor.handle (fds[1]);
    _writeOp = IoOperation::makeWrite (_pipeDescriptor, chunk, sizeof (chunk), this);
    ASSERT_EQ (proactor.submit (_writeOp, _timeout, true, true), 0) << join::lastError.message ();

    proactor.stop ();
    th.join ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE ((_op == &_readOp) || (_op == &_writeOp));
        ASSERT_EQ (_result, -ECANCELED);
        ASSERT_EQ (_cancellations, 2);
        _op = nullptr;
        _result = 0;
    }

    ::close (fds[0]);
    ::close (fds[1]);

    // stop the proactor from within a completion handler.
    {
        Thread runner;
        SqpollProactor local;
        runner = Thread ([&local] () {
            local.run ();
        });

        _handlerProactor = &local;
        _stopFromHandler = true;

        _serverDescriptor.handle (_server.handle ());
        _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
        EXPECT_EQ (local.submit (_readOp, true, true), 0) << join::lastError.message ();
        EXPECT_EQ (_client.writeExactly ("stop", 4), 0) << join::lastError.message ();

        bool completed = false;

        {
            ScopedLock<Mutex> lock (_mut);
            completed = _cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
                return (_op == &_readOp) && (_result > 0);
            });
            _op = nullptr;
            _result = 0;
        }

        local.stop ();
        runner.join ();

        ASSERT_TRUE (completed);
        ASSERT_FALSE (_stopFromHandler);
        ASSERT_FALSE (local.isRunning ());

        _handlerProactor = nullptr;
    }

    for (int i = 0; i < 32; ++i)
    {
        Thread loop;
        SqpollProactor concurrent;
        loop = Thread ([&concurrent] () {
            concurrent.run ();
        });
        while (!concurrent.isRunning ())
        {
        }

        std::atomic<bool> go{false};
        auto stopper = [&concurrent, &go] () {
            while (!go.load (std::memory_order_acquire))
            {
            }
            concurrent.stop ();
        };

        Thread first (stopper);
        Thread second (stopper);
        Thread third (stopper);
        Thread fourth (stopper);

        go.store (true, std::memory_order_release);

        first.join ();
        second.join ();
        third.join ();
        fourth.join ();

        ASSERT_FALSE (concurrent.isRunning ());

        loop.join ();
    }

    Thread orphan;
    {
        SqpollProactor dying;
        orphan = Thread ([&dying] () {
            dying.run ();
        });
        while (!dying.isRunning ())
        {
        }
    }
    orphan.join ();
}

/**
 * @brief Test submit.
 */
TEST_F (SqpollProactorTest, submit)
{
    Thread th;
    SqpollProactor proactor;
    th = Thread ([&proactor] () {
        proactor.run ();
    });

    _readOp = IoOperation::makeRead (_invalidDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    IoOperation none;
    ASSERT_EQ (proactor.submit (none, true, true), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    int closed = ::socket (AF_UNIX, SOCK_STREAM, 0);
    ASSERT_NE (closed, -1) << strerror (errno);
    ASSERT_EQ (::close (closed), 0) << strerror (errno);
    IoDescriptor closedDescriptor;
    closedDescriptor.handle (closed);
    _spareOp = IoOperation::makeRead (closedDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_spareOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_spareOp && _result == -EBADF;
        }));
        _op = nullptr;
        _result = 0;
    }

    int silent[2];
    ASSERT_EQ (::socketpair (AF_UNIX, SOCK_STREAM, 0, silent), 0) << strerror (errno);
    ASSERT_EQ (::write (silent[1], "x", 1), 1) << strerror (errno);

    IoDescriptor silentDescriptor;
    silentDescriptor.handle (silent[0]);
    _spareOp = IoOperation::makeRead (silentDescriptor, _buf, sizeof (_buf), nullptr);
    ASSERT_EQ (proactor.submit (_spareOp, true, true), 0) << join::lastError.message ();

    auto deadline = std::chrono::steady_clock::now () + _timeout;
    while ((_spareOp.state.load () == IoOperation::State::Submitted) && (std::chrono::steady_clock::now () < deadline))
    {
        std::this_thread::yield ();
    }
    ASSERT_NE (_spareOp.state.load (), IoOperation::State::Submitted);

    ASSERT_EQ (proactor.detach (silentDescriptor), 0) << join::lastError.message ();
    ASSERT_EQ (::close (silent[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (silent[1]), 0) << strerror (errno);

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();

    ASSERT_EQ (proactor.submit (_readOp, true, true), -1);
    ASSERT_EQ (join::lastError, std::errc::device_or_resource_busy);

    _invalidOp = IoOperation::makeRead (_invalidDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_invalidOp, true, false), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_invalidOp && _result == -EBADF;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (proactor.submit (_invalidOp, true, false), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_invalidOp && _result == -EBADF;
        }));
        _op = nullptr;
        _result = 0;
    }

    char spare[16] = {};
    _spareOp = IoOperation::makeRead (_serverDescriptor, spare, sizeof (spare), this);
    ASSERT_EQ (proactor.submit (_spareOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (_spareOp, true, true), -1);
    ASSERT_EQ (join::lastError, std::errc::device_or_resource_busy);

    int base = 0;
    IoOperation* first = nullptr;

    {
        ScopedLock<Mutex> lock (_mut);
        base = _completions;
    }

    ASSERT_EQ (_client.writeExactly ("first", 5), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _completions == base + 1 && _result == 5;
        }));
        first = _op;
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (_client.writeExactly ("second", 6), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _completions == base + 2 && _result == 6;
        }));
        ASSERT_NE (_op, first);
        _op = nullptr;
        _result = 0;
    }

    ASSERT_TRUE ((first == &_readOp) || (first == &_spareOp));
    ASSERT_EQ (std::string ((first == &_readOp) ? _buf : spare, 5), "first");
    ASSERT_EQ (std::string ((first == &_readOp) ? spare : _buf, 6), "second");

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();

    ASSERT_EQ (proactor.cancel (_readOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (::dup2 (_server.handle (), 512), 512) << strerror (errno);
    _unknownDescriptor.handle (512);
    _readOp = IoOperation::makeRead (_unknownDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.cancel (_readOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }
    ASSERT_EQ (::close (512), 0) << strerror (errno);

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, 10ms, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ETIMEDOUT;
        }));
        ASSERT_EQ (_readOp.timer, 0);
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (proactor.submit (_readOp, 10s, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("timed", 5), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == 5;
        }));
        ASSERT_EQ (_readOp.timer, 0);
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (proactor.submit (_readOp, 10s, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.cancel (_readOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        ASSERT_EQ (_readOp.timer, 0);
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (proactor.submit (_readOp, std::chrono::steady_clock::now () - 1s, true, true), 0)
        << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ETIMEDOUT;
        }));
        _op = nullptr;
        _result = 0;
    }

    int fds[2];
    ASSERT_EQ (::pipe2 (fds, O_NONBLOCK), 0) << strerror (errno);

    _deleteFromHandler = new IoDescriptor (fds[0]);
    _readOp = IoOperation::makeRead (*_deleteFromHandler, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (::write (fds[1], "x", 1), 1) << strerror (errno);
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == 1;
        }));
        ASSERT_EQ (_deleteFromHandler, nullptr);
        _op = nullptr;
        _result = 0;
    }

    ::close (fds[0]);
    ::close (fds[1]);

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this, -1, true);
    ASSERT_EQ (proactor.submit (_readOp, 10s, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    _readOp = IoOperation::makePollMulti (_serverDescriptor, POLLIN, this);
    ASSERT_EQ (proactor.submit (_readOp, 10s, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    _spareOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_spareOp, 10s, true, true), 0) << join::lastError.message ();

    SqpollProactor::InvokeHandler fill = [&proactor] () {
        while (proactor.wheel ().setOneShot (1h, [] () {
        }) != -1)
        {
        }
        return 0;
    };
    ASSERT_EQ (proactor.invoke (&fill), 0) << join::lastError.message ();

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, 10s, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::OutOfMemory);

    struct Stopped : public CompletionHandler
    {
        void onCancel (IoOperation&, int result) override
        {
            _result = result;
        }

        int _result = 0;
    } stopped;

    struct Counter : CompletionHandler
    {
        void onCancel (IoOperation&, int) override
        {
            ++cancelled;
        }

        int cancelled = 0;
    } counter;

    std::vector<IoOperation> polls (2 * join::IoSqpollPolicy::sqEntries);
    size_t submitted = 0;
    SqpollProactor::InvokeHandler flood = [&proactor, &polls, &counter, &submitted] () {
        for (IoOperation& poll : polls)
        {
            poll = IoOperation::makePoll (_serverDescriptor, POLLIN, &counter);
            submitted += (proactor.submit (poll) == 0);
        }
        return 0;
    };
    ASSERT_EQ (proactor.invoke (&flood), 0) << join::lastError.message ();
    ASSERT_EQ (submitted, polls.size ());

    std::error_code errc;
    int result = 0;
    std::atomic<bool> queued{false};
    SqpollProactor::InvokeHandler stopThenSubmit = [&proactor, &result, &errc, &queued] () {
        while (!queued.load (std::memory_order_acquire))
        {
        }
        proactor.stop ();
        result = proactor.submit (_readOp);
        errc = join::lastError;
        return 0;
    };
    ASSERT_EQ (proactor.invoke (&stopThenSubmit, false), 0) << join::lastError.message ();
    _invalidOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), &stopped);
    ASSERT_EQ (proactor.submit (_invalidOp, true, false), 0) << join::lastError.message ();
    queued.store (true, std::memory_order_release);
    th.join ();
    ASSERT_EQ (result, -1);
    ASSERT_EQ (errc, std::errc::operation_canceled);
    ASSERT_EQ (_readOp.state.load (), IoOperation::State::Idle);
    ASSERT_EQ (stopped._result, -ECANCELED);
    ASSERT_EQ (_invalidOp.state.load (), IoOperation::State::Idle);
    ASSERT_EQ (counter.cancelled, static_cast<int> (polls.size ()));

    ASSERT_EQ (_cancelled, &_spareOp);
    ASSERT_EQ (_spareOp.timer, 0);
}

/**
 * @brief Test cancel.
 */
TEST_F (SqpollProactorTest, cancel)
{
    Thread th;
    SqpollProactor proactor;
    th = Thread ([&proactor] () {
        proactor.run ();
    });

    _readOp = IoOperation::makeRead (_invalidDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.cancel (_readOp, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::NotFound);

    IoOperation none;
    ASSERT_EQ (proactor.cancel (none, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::NotFound);

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.cancel (_readOp, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::NotFound);

    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();

    _spareOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    _spareOp.state = IoOperation::State::Submitted;
    ASSERT_EQ (proactor.cancel (_spareOp, true, true), 0) << join::lastError.message ();
    _spareOp.state = IoOperation::State::Idle;

    ASSERT_EQ (proactor.cancel (_readOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.cancel (_readOp, false, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }

    // cancel an operation from within a completion handler.
    _clientDescriptor.handle (_client.handle ());
    _spareOp = IoOperation::makeRead (_clientDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_spareOp, true, true), 0) << join::lastError.message ();

    _handlerProactor = &proactor;
    _cancelTarget = &_spareOp;
    _cancelResult = -1;
    _cancelled = nullptr;

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("cancel", 6), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_cancelled == &_spareOp) && (_completions >= 1);
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (_cancelResult, 0);
    _handlerProactor = nullptr;

    // cancel operations queued behind another one.
    char middle[16] = {}, tail[16] = {};
    IoOperation tailOp = IoOperation::makeRead (_serverDescriptor, tail, sizeof (tail), this);

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    _spareOp = IoOperation::makeRead (_serverDescriptor, middle, sizeof (middle), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (_spareOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (tailOp, true, true), 0) << join::lastError.message ();

    ASSERT_EQ (proactor.cancel (_spareOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _cancelled == &_spareOp;
        }));
    }

    ASSERT_EQ (proactor.cancel (tailOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _cancelled == &tailOp;
        }));
    }

    ASSERT_EQ (_client.writeExactly ("queued", 6), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == 6;
        }));
        _op = nullptr;
        _result = 0;
    }

    _unknownDescriptor.handle (4096);
    _spareOp = IoOperation::makeRead (_unknownDescriptor, _buf, sizeof (_buf), this);
    _spareOp.state = IoOperation::State::Submitted;
    ASSERT_EQ (proactor.cancel (_spareOp, true, true), 0) << join::lastError.message ();
    _spareOp.state = IoOperation::State::Idle;

    while (::send (_server.handle (), tail, sizeof (tail), MSG_DONTWAIT) > 0)
    {
    }

    _readOp = IoOperation::makePoll (_serverDescriptor, POLLIN, this);
    _writeOp = IoOperation::makePoll (_serverDescriptor, POLLOUT, this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (_writeOp, true, true), 0) << join::lastError.message ();

    ASSERT_EQ (proactor.cancel (_readOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _cancelled == &_readOp;
        }));
    }

    ASSERT_EQ (proactor.cancel (_writeOp, true, true), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _cancelled == &_writeOp;
        }));
    }

    int base = 0;

    {
        ScopedLock<Mutex> lock (_mut);
        base = _completions + _cancellations;
    }

    _handlerProactor = &proactor;
    _cancelTarget = &_spareOp;

    _readOp = IoOperation::makePoll (_serverDescriptor, POLLIN, this);
    _spareOp = IoOperation::makePoll (_serverDescriptor, POLLIN, this);
    tailOp = IoOperation::makePoll (_serverDescriptor, POLLIN, this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (_spareOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (tailOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("next", 4), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_completions + _cancellations) == (base + 3);
        }));
    }

    int fds[2];
    ASSERT_EQ (::socketpair (AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds), 0) << strerror (errno);

    IoDescriptor first, second;
    first.handle (fds[0]);
    second.handle (fds[1]);

    _cancelTarget = &_readOp;
    _cancelResult = -1;
    _cancelled = nullptr;

    _readOp = IoOperation::makePollMulti (first, POLLIN, this);
    _spareOp = IoOperation::makePoll (second, POLLIN, this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (_spareOp, true, true), 0) << join::lastError.message ();

    SqpollProactor::InvokeHandler fill = [&fds] () {
        ::send (fds[0], "a", 1, 0);
        ::send (fds[1], "b", 1, 0);
        return 0;
    };
    ASSERT_EQ (proactor.invoke (&fill), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _cancelled == &_readOp;
        }));
    }

    ASSERT_EQ (_cancelResult, 0);

    ASSERT_EQ (proactor.detach (first), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.detach (second), 0) << join::lastError.message ();
    ASSERT_EQ (::close (fds[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (fds[1]), 0) << strerror (errno);

    _handlerProactor = nullptr;

    proactor.stop ();
    th.join ();
}

/**
 * @brief Test flush.
 */
TEST_F (SqpollProactorTest, flush)
{
    Thread th;
    SqpollProactor proactor;
    th = Thread ([&proactor] () {
        proactor.run ();
    });

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, false, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.flush (true), 0) << join::lastError.message ();

    ASSERT_EQ (_client.writeExactly ("flush", strlen ("flush"), _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result > 0;
        }));
        ASSERT_EQ (std::string (_buf, _result), "flush");
        _op = nullptr;
        _result = 0;
    }

    proactor.stop ();
    th.join ();
}

/**
 * @brief Test SQE chaining.
 */
TEST_F (SqpollProactorTest, chain)
{
    Thread th;
    SqpollProactor proactor;
    th = Thread ([&proactor] () {
        proactor.run ();
    });

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _writeOp = IoOperation::makeWrite (_serverDescriptor, "ping", 4, this, -1, true);
    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);

    ASSERT_EQ (proactor.submit (_writeOp, false, true), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result == 4;
        }));
        _op = nullptr;
        _result = 0;
    }

    char tmp[4];
    ASSERT_EQ (_client.readExactly (tmp, 4, _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("pong", 4, _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result > 0;
        }));
        ASSERT_EQ (std::string (_buf, _result), "pong");
        _op = nullptr;
        _result = 0;
    }

    std::vector<char> data (8 * 1024 * 1024, 'x');
    std::vector<char> received (data.size ());

    _writeOp = IoOperation::makeSend (_serverDescriptor, data.data (), data.size (), MSG_NOSIGNAL, this, true);
    _spareOp = IoOperation::makeSend (_serverDescriptor, "tail", 4, MSG_NOSIGNAL, this);

    SqpollProactor::InvokeHandler fn = [&proactor] () {
        EXPECT_EQ (proactor.submit (_writeOp, false), 0) << join::lastError.message ();
        EXPECT_EQ (proactor.submit (_spareOp, true), 0) << join::lastError.message ();
        return 0;
    };
    ASSERT_EQ (proactor.invoke (&fn), 0) << join::lastError.message ();

    ASSERT_EQ (_client.readExactly (received.data (), received.size (), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (received, data);
    ASSERT_EQ (_client.readExactly (tmp, 4, _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (tmp, 4), "tail");

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_spareOp && _result == 4;
        }));
        _op = nullptr;
        _result = 0;
    }

    proactor.stop ();
    th.join ();
}

/**
 * @brief Test suspend.
 */
TEST_F (SqpollProactorTest, suspend)
{
    auto& proactor = SqpollProactorThread::proactor ();
    const char* msg = "suspend";


    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();

    proactor.suspend (_readOp);
    EXPECT_EQ (_client.writeExactly (msg, strlen (msg)), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        EXPECT_FALSE (_cond.timedWait (lock, std::chrono::milliseconds (100), [&] () {
            return _op == &_readOp;
        }));
    }

    proactor.resume (_readOp, *this);

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_result > 0);
        }));
        ASSERT_EQ (std::string (_buf, _result), "suspend");
        _op = nullptr;
        _result = 0;
    }
    // suspend the completing operation from within its own handler.
    _handlerProactor = &proactor;
    _suspendFromHandler = true;

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (proactor.submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("busy", 4), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_result > 0);
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_FALSE (_suspendFromHandler);
    _handlerProactor = nullptr;
}

/**
 * @brief Test invoke.
 */
TEST_F (SqpollProactorTest, invoke)
{
    Thread th;
    SqpollProactor proactor;
    th = Thread ([&proactor] () {
        proactor.run ();
    });

    ASSERT_EQ (proactor.invoke (nullptr), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    SqpollProactor::InvokeHandler empty;
    ASSERT_EQ (proactor.invoke (&empty), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    std::atomic<int> counter{0};

    SqpollProactor::InvokeHandler nested = [&counter] () {
        ++counter;
        return 0;
    };
    SqpollProactor::InvokeHandler fn = [&proactor, &nested, &counter] () {
        EXPECT_TRUE (proactor.isLoopThread ());
        EXPECT_EQ (proactor.invoke (&nested), 0);
        ++counter;
        return 0;
    };

    ASSERT_EQ (proactor.invoke (&fn), 0) << join::lastError.message ();
    ASSERT_EQ (counter.load (), 2);

    ASSERT_EQ (proactor.invoke (&nested, false), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.invoke (&nested), 0) << join::lastError.message ();
    ASSERT_EQ (counter.load (), 4);

    proactor.stop ();
    th.join ();
}

#ifdef JOIN_HAS_NUMA
/**
 * @brief Test mbind.
 */
TEST_F (SqpollProactorTest, mbind)
{
    SqpollProactor proactor;

    ASSERT_EQ (proactor.mbind (0), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.mbind (-1), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);
}
#endif

/**
 * @brief Test mlock.
 */
TEST_F (SqpollProactorTest, mlock)
{
    SqpollProactor proactor;

    ASSERT_EQ (proactor.mlock (), 0) << join::lastError.message ();
}

/**
 * @brief Test isRunning.
 */
TEST_F (SqpollProactorTest, isRunning)
{
    Thread th;
    SqpollProactor proactor;

    ASSERT_FALSE (proactor.isRunning ());

    th = Thread ([&proactor] () {
        proactor.run ();
    });
    while (!proactor.isRunning ())
    {
    }

    ASSERT_TRUE (proactor.isRunning ());

    proactor.stop ();
    th.join ();

    ASSERT_FALSE (proactor.isRunning ());
}

/**
 * @brief Test waitStopped.
 */
TEST_F (SqpollProactorTest, waitStopped)
{
    Thread th;
    SqpollProactor proactor;

    proactor.waitStopped ();

    th = Thread ([&proactor] () {
        proactor.run ();
    });
    while (!proactor.isRunning ())
    {
    }

    proactor.stop (false);
    proactor.waitStopped ();

    ASSERT_FALSE (proactor.isRunning ());

    th.join ();
}

/**
 * @brief Test wheel.
 */
TEST_F (SqpollProactorTest, wheel)
{
    Thread th;
    SqpollProactor proactor;
    std::atomic<int> before{0}, after{0}, inside{0}, count{0};
    std::atomic<int64_t> elapsed{0};

    ASSERT_GT (proactor.wheel ().setOneShot (10ms,
                                             [&before] () {
                                                 ++before;
                                             }),
               0);

    ssize_t idle = proactor.wheel ().setOneShot (10ms, [] () {
    });
    ASSERT_GT (idle, 0);
    ASSERT_EQ (proactor.wheel ().cancel (idle, true), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    th = Thread ([&proactor] () {
        proactor.run ();
    });
    while (!proactor.isRunning ())
    {
    }

    std::this_thread::sleep_for (50ms);
    EXPECT_EQ (before, 1);

    const auto origin = std::chrono::steady_clock::now ();
    ASSERT_GT (proactor.wheel ().setOneShot (30ms,
                                             [&after, &elapsed, origin] () {
                                                 elapsed = std::chrono::duration_cast<std::chrono::microseconds> (
                                                               std::chrono::steady_clock::now () - origin)
                                                               .count ();
                                                 ++after;
                                             }),
               0);

    SqpollProactor::InvokeHandler fn = [&proactor, &inside] () {
        proactor.wheel ().setOneShot (10ms, [&inside] () {
            ++inside;
        });
        return 0;
    };
    ASSERT_EQ (proactor.invoke (&fn), 0) << join::lastError.message ();

    std::this_thread::sleep_for (100ms);
    EXPECT_EQ (after, 1);
    EXPECT_GE (elapsed, 30000);
    EXPECT_EQ (inside, 1);

    // armed from the proactor thread with an empty wheel.
    ASSERT_EQ (proactor.invoke (&fn), 0) << join::lastError.message ();
    std::this_thread::sleep_for (30ms);
    EXPECT_EQ (inside, 2);

    int id = -1;
    SqpollProactor::InvokeHandler interval = [&proactor, &count, &id] () {
        id = proactor.wheel ().setInterval (5ms, [&count] () {
            ++count;
        });
        return 0;
    };
    ASSERT_EQ (proactor.invoke (&interval), 0) << join::lastError.message ();
    ASSERT_GT (id, 0);
    std::this_thread::sleep_for (100ms);
    ASSERT_EQ (proactor.wheel ().cancel (id, true), 0) << join::lastError.message ();
    const int fired = count;
    EXPECT_GT (fired, 10);
    std::this_thread::sleep_for (50ms);
    EXPECT_EQ (count, fired);

    id = proactor.wheel ().setOneShot (50ms, [&count] () {
        ++count;
    });
    ASSERT_GT (id, 0);
    ASSERT_EQ (proactor.wheel ().cancel (id, true), 0) << join::lastError.message ();
    std::this_thread::sleep_for (100ms);
    EXPECT_EQ (count, fired);
    ASSERT_EQ (proactor.wheel ().cancel (id), -1);
    ASSERT_EQ (join::lastError, Errc::NotFound);

    id = proactor.wheel ().setOneShot (std::chrono::nanoseconds::max (), [&count] () {
        ++count;
    });
    ASSERT_GT (id, 0);
    std::this_thread::sleep_for (10ms);
    ASSERT_EQ (proactor.invoke (&fn), 0) << join::lastError.message ();
    std::this_thread::sleep_for (30ms);
    EXPECT_EQ (inside, 3);
    EXPECT_EQ (count, fired);
    ASSERT_EQ (proactor.wheel ().cancel (id, true), 0) << join::lastError.message ();

    proactor.stop ();
    th.join ();
}

/**
 * @brief Test fixedBuffer method.
 */
TEST_F (SqpollProactorTest, fixedBuffer)
{
    join::BasicProactor<FixedPolicy> proactor;

    char* buf = proactor.fixedBuffer ().acquire (4096);
    ASSERT_NE (buf, nullptr) << join::lastError.message ();
    ASSERT_TRUE (proactor.fixedBuffer ().owns (buf, 4096));
    proactor.fixedBuffer ().release (buf);
}

/**
 * @brief Test registerBufferRing and unregisterBufferRing.
 */
TEST_F (SqpollProactorTest, registerBufferRing)
{
    Thread th;
    SqpollProactor proactor;

    LocalMem::SlabAllocator<4, 256> allocator;

    ASSERT_EQ (proactor.registerBufferRing (0, allocator), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (proactor.registerBufferRing (allocator), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (proactor.unregisterBufferRing (0), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    th = Thread ([&proactor] () {
        proactor.run ();
    });
    while (!proactor.isRunning ())
    {
    }

    ASSERT_EQ (proactor.unregisterBufferRing (0), -1);
    ASSERT_EQ (join::lastError, Errc::NotFound);

    ASSERT_EQ (proactor.registerBufferRing (0, allocator), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.registerBufferRing (0, allocator), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);
    ASSERT_EQ (allocator.tryAllocate (256), nullptr);

    ASSERT_EQ (proactor.unregisterBufferRing (0), 0) << join::lastError.message ();
    ASSERT_NE (allocator.tryAllocate (256), nullptr);

    ASSERT_EQ (proactor.registerBufferRing (1, allocator), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);

    LocalMem::SlabAllocator<4, 256> first, second;

    ASSERT_EQ (proactor.registerBufferRing (0, first), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.registerBufferRing (second), 1) << join::lastError.message ();
    ASSERT_EQ (proactor.registerBufferRing (allocator), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);

    ASSERT_EQ (proactor.unregisterBufferRing (0), 0) << join::lastError.message ();
    ASSERT_EQ (proactor.unregisterBufferRing (1), 0) << join::lastError.message ();

    proactor.stop ();
    th.join ();

    LocalMem::SlabAllocator<4, 256> kept;

    {
        Thread runner;
        SqpollProactor scoped;
        runner = Thread ([&scoped] () {
            scoped.run ();
        });
        while (!scoped.isRunning ())
        {
        }

        ASSERT_EQ (scoped.registerBufferRing (0, kept), 0) << join::lastError.message ();

        scoped.stop ();
        runner.join ();
    }

    ASSERT_NE (kept.tryAllocate (256), nullptr);
}

/**
 * @brief Test asyncPoll.
 */
TEST_F (SqpollProactorTest, asyncPoll)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _writeOp = IoOperation::makePoll (_serverDescriptor, POLLOUT, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_writeOp) && ((_result & POLLOUT) != 0);
        }));
        _op = nullptr;
        _result = 0;
    }

    _readOp = IoOperation::makePoll (_serverDescriptor, POLLIN, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("asyncPoll", strlen ("asyncPoll"), _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && ((_result & POLLIN) != 0);
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (_server.readExactly (_buf, strlen ("asyncPoll"), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (_buf, strlen ("asyncPoll")), "asyncPoll");

    int fd = ::memfd_create ("asyncPoll", MFD_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);

    IoDescriptor fileDescriptor;
    fileDescriptor.handle (fd);
    _readOp = IoOperation::makePoll (fileDescriptor, POLLIN, this);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && ((_result & POLLIN) != 0);
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().detach (fileDescriptor), 0) << join::lastError.message ();
    ASSERT_EQ (::close (fd), 0) << strerror (errno);
}

/**
 * @brief Test asyncPollMulti.
 */
TEST_F (SqpollProactorTest, asyncPollMulti)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _completions = 0;
    _readOp = IoOperation::makePollMulti (_serverDescriptor, POLLIN, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    for (int i = 0; i < 2; ++i)
    {
        ASSERT_EQ (_client.writeExactly ("poll", 4, _timeout), 0) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
                return (_op == &_readOp) && (_completions >= (i + 1));
            }));
            ASSERT_NE (_result & POLLIN, 0);
        }

        ASSERT_EQ (_server.readExactly (_buf, 4, _timeout), 0) << join::lastError.message ();
    }

    // a read queued behind the armed poll.
    char spare[16] = {};
    _spareOp = IoOperation::makeRead (_serverDescriptor, spare, sizeof (spare), this);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_spareOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("read", 4, _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _spareResult == 4;
        }));
        ASSERT_EQ (std::string (spare, 4), "read");
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test async connect.
 */
TEST_F (SqpollProactorTest, asyncConnect)
{
    Tcp::Endpoint endpoint{_host, _port};

    ASSERT_EQ (_client.open (Tcp::v4 ()), 0) << join::lastError.message ();

    _clientDescriptor.handle (_client.handle ());
    _readOp = IoOperation::makeConnect (_clientDescriptor, endpoint.addr (), endpoint.length (), this);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    _serverDescriptor.handle (_server.handle ());

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == 0;
        }));
        _op = nullptr;
        _result = 0;
    }

    _readOp = IoOperation::makeConnect (_clientDescriptor, endpoint.addr (), endpoint.length (), this);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -EISCONN;
        }));
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test async accept.
 */
TEST_F (SqpollProactorTest, asyncAccept)
{
    _acceptor.close ();
    ASSERT_EQ (_acceptor.create ({_host, _port}, SOCK_CLOEXEC | SOCK_NONBLOCK), 0) << join::lastError.message ();
    _acceptorDescriptor.handle (_acceptor.handle ());

    ASSERT_EQ (SqpollProactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::affinity (), 0);
    ASSERT_EQ (SqpollProactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (SqpollProactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (SqpollProactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (SqpollProactorThread::handle (), 0);

    sockaddr_storage addr = {};
    socklen_t addrlen = sizeof (addr);
    _readOp = IoOperation::makeAccept (_acceptorDescriptor, reinterpret_cast<sockaddr*> (&addr), &addrlen,
                                       SOCK_NONBLOCK | SOCK_CLOEXEC, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result >= 0;
        }));
        ::close (_result);
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test multishot accept.
 */
TEST_F (SqpollProactorTest, asyncAcceptMulti)
{
    _acceptor.close ();
    ASSERT_EQ (_acceptor.create ({_host, _port}, SOCK_CLOEXEC | SOCK_NONBLOCK), 0) << join::lastError.message ();
    _acceptorDescriptor.handle (_acceptor.handle ());

    _completions = 0;
    _readOp = IoOperation::makeAcceptMulti (_acceptorDescriptor, SOCK_NONBLOCK | SOCK_CLOEXEC, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    for (int i = 0; i < 2; ++i)
    {
        Tcp::Socket client (Tcp::Socket::NonBlocking);

        if (client.connect ({_host, _port}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (client.waitConnected (_timeout)) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
                return (_op == &_readOp) && (_completions == (i + 1));
            }));
            ASSERT_GE (_result, 0) << join::lastError.message ();
            ::close (_result);
        }

        client.close ();
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), -1);

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test async write.
 */
TEST_F (SqpollProactorTest, asyncWrite)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    ASSERT_EQ (SqpollProactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::affinity (), 0);
    ASSERT_EQ (SqpollProactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (SqpollProactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (SqpollProactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (SqpollProactorThread::handle (), 0);

    const char* msg = "asyncWrite";
    _writeOp = IoOperation::makeWrite (_serverDescriptor, msg, strlen (msg), this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result > 0;
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (msg)));
        _op = nullptr;
        _result = 0;
    }

    char rbuf[256] = {};
    ASSERT_EQ (_client.readExactly (rbuf, strlen (msg), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (rbuf, strlen (msg)), msg);

    char* regbuf = FixedProactorThread::proactor ().fixedBuffer ().acquire (sizeof (_buf));
    ASSERT_NE (regbuf, nullptr) << join::lastError.message ();
    ::memcpy (regbuf, msg, strlen (msg));

    _writeOp = IoOperation::makeWrite (_serverDescriptor, regbuf, strlen (msg), this);
    ASSERT_EQ (FixedProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result > 0;
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (msg)));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (_client.readExactly (rbuf, strlen (msg), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (rbuf, strlen (msg)), msg);

    FixedProactorThread::proactor ().fixedBuffer ().release (regbuf);

    int fds[2] = {-1, -1};
    ASSERT_EQ (::pipe2 (fds, O_NONBLOCK), 0) << strerror (errno);
    _memDescriptor.handle (fds[1]);
    _writeOp = IoOperation::makeWrite (_memDescriptor, "XY", 2, this, 2);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result != 0;
        }));
        ASSERT_EQ (_result, 2);
        _op = nullptr;
        _result = 0;
    }

    char check[6] = {};
    ASSERT_EQ (::read (fds[0], check, sizeof (check)), 2) << strerror (errno);
    ASSERT_EQ (std::string (check, 2), "XY");
    ASSERT_EQ (::close (fds[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (fds[1]), 0) << strerror (errno);

    int fd = ::memfd_create ("asyncWrite", MFD_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);
    ASSERT_EQ (::write (fd, "abcdef", 6), 6) << strerror (errno);

    _memDescriptor.handle (fd);
    _writeOp = IoOperation::makeWrite (_memDescriptor, "XY", 2, this, 2);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result != 0;
        }));
        ASSERT_EQ (_result, 2);
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (::pread (fd, check, sizeof (check), 0), 6) << strerror (errno);
    ASSERT_EQ (std::string (check, sizeof (check)), "abXYef");
    ASSERT_EQ (::close (fd), 0) << strerror (errno);
}

/**
 * @brief Test async read.
 */
TEST_F (SqpollProactorTest, asyncRead)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    ASSERT_EQ (SqpollProactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::affinity (), 0);
    ASSERT_EQ (SqpollProactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (SqpollProactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (SqpollProactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (SqpollProactorThread::handle (), 0);

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("asyncRead", strlen ("asyncRead"), _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result > 0;
        }));
        ASSERT_EQ (std::string (_buf, _result), "asyncRead");
        _op = nullptr;
        _result = 0;
    }

    char* regbuf = FixedProactorThread::proactor ().fixedBuffer ().acquire (sizeof (_buf));
    ASSERT_NE (regbuf, nullptr) << join::lastError.message ();

    _readOp = IoOperation::makeRead (_serverDescriptor, regbuf, sizeof (_buf), this);
    ASSERT_EQ (FixedProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("asyncRead", strlen ("asyncRead"), _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result > 0;
        }));
        ASSERT_EQ (std::string (regbuf, _result), "asyncRead");
        _op = nullptr;
        _result = 0;
    }

    FixedProactorThread::proactor ().fixedBuffer ().release (regbuf);

    int fds[2] = {-1, -1};
    ASSERT_EQ (::pipe2 (fds, O_NONBLOCK), 0) << strerror (errno);
    ASSERT_EQ (::write (fds[1], "abcdef", 6), 6) << strerror (errno);
    _memDescriptor.handle (fds[0]);
    _readOp = IoOperation::makeRead (_memDescriptor, _buf, 2, this, 2);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result != 0;
        }));
        ASSERT_EQ (_result, 2);
        ASSERT_EQ (std::string (_buf, 2), "ab");
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (::close (fds[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (fds[1]), 0) << strerror (errno);

    int fd = ::memfd_create ("asyncRead", MFD_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);
    ASSERT_EQ (::write (fd, "abcdef", 6), 6) << strerror (errno);

    _memDescriptor.handle (fd);
    _readOp = IoOperation::makeRead (_memDescriptor, _buf, 2, this, 2);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result != 0;
        }));
        ASSERT_EQ (_result, 2);
        ASSERT_EQ (std::string (_buf, 2), "cd");
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (::close (fd), 0) << strerror (errno);
}

/**
 * @brief Test async sendmsg.
 */
TEST_F (SqpollProactorTest, asyncSendmsg)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    ASSERT_EQ (SqpollProactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::affinity (), 0);
    ASSERT_EQ (SqpollProactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (SqpollProactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (SqpollProactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (SqpollProactorThread::handle (), 0);

    const char* payload = "asyncSendmsg";
    iovec iov = {.iov_base = const_cast<char*> (payload), .iov_len = strlen (payload)};
    msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    _writeOp = IoOperation::makeSendmsg (_serverDescriptor, &msg, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result > 0;
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (payload)));
        _op = nullptr;
        _result = 0;
    }

    char rbuf[256] = {};
    ASSERT_EQ (_client.readExactly (rbuf, strlen (payload), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (rbuf, strlen (payload)), payload);
}

/**
 * @brief Test async zero-copy sendmsg.
 */
TEST_F (SqpollProactorTest, asyncSendmsgZc)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    const char* payload = "asyncSendmsgZc";
    iovec iov = {.iov_base = const_cast<char*> (payload), .iov_len = strlen (payload)};
    msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    _writeOp = IoOperation::makeSendmsgZc (_serverDescriptor, &msg, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result > 0;
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (payload)));
        _op = nullptr;
        _result = 0;
    }

    char rbuf[256] = {};
    ASSERT_EQ (_client.readExactly (rbuf, strlen (payload), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (rbuf, strlen (payload)), payload);
}

/**
 * @brief Test async recvmsg.
 */
TEST_F (SqpollProactorTest, asyncRecvmsg)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    ASSERT_EQ (SqpollProactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::affinity (), 0);
    ASSERT_EQ (SqpollProactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (SqpollProactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (SqpollProactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (SqpollProactorThread::handle (), 0);

    iovec iov = {.iov_base = _buf, .iov_len = sizeof (_buf)};
    msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    _readOp = IoOperation::makeRecvmsg (_serverDescriptor, &msg, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("asyncRecvmsg", strlen ("asyncRecvmsg"), _timeout), 0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result > 0;
        }));
        ASSERT_EQ (std::string (_buf, _result), "asyncRecvmsg");
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test multishot recvmsg.
 */
TEST_F (SqpollProactorTest, asyncRecvmsgMulti)
{
    Udp::Socket server (Udp::Socket::NonBlocking), client (Udp::Socket::Blocking);
    ASSERT_EQ (server.bind ({_host, _port}), 0) << join::lastError.message ();

    Udp::Endpoint to (_host, _port);

    sockaddr_storage name = {};
    iovec iov = {};
    msghdr msg = {};
    msg.msg_name = &name;
    msg.msg_namelen = sizeof (name);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    _datagramDescriptor.handle (server.handle ());
    _readOp = IoOperation::makeRecvmsgMulti (_datagramDescriptor, 1, &msg, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), -1);

    LocalMem::SlabAllocator<4, sizeof (_buf)> arena;
    ASSERT_EQ (SqpollProactorThread::proactor ().registerBufferRing (0, arena), 0) << join::lastError.message ();

    _completions = 0;
    _readOp = IoOperation::makeRecvmsgMulti (_datagramDescriptor, 0, &msg, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    const char* payload = "asyncRecvmsgMulti";

    ASSERT_EQ (client.writeTo (payload, strlen (payload), to), static_cast<ssize_t> (strlen (payload)))
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_completions == 1);
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (payload)));
        ASSERT_EQ (std::string (_buf, _result), payload);
        ASSERT_EQ (_iovlen, static_cast<size_t> (_result));
        ASSERT_GT (_namelen, 0U);
        ASSERT_EQ (_control, nullptr);
    }

    char big[sizeof (_buf)];
    ::memset (big, 'x', sizeof (big));

    ASSERT_EQ (client.writeTo (big, sizeof (big), to), static_cast<ssize_t> (sizeof (big)))
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_completions == 2);
        }));
        ASSERT_GT (_result, 0);
        ASSERT_LT (_result, static_cast<int> (sizeof (big)));
        ASSERT_NE (_flags & MSG_TRUNC, 0);
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().unregisterBufferRing (0), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_result == -ECANCELED);
        }));
        _op = nullptr;
        _result = 0;
    }

    for (int i = 0; i < 4; ++i)
    {
        _completions = 0;

        ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
        ASSERT_EQ (client.writeTo (payload, 0, to), 0) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
                return (_op == &_readOp) && (_completions == 1);
            }));
            ASSERT_EQ (_result, 0);
            ASSERT_EQ (_iovlen, 0U);
            _op = nullptr;
        }
    }

    _completions = 0;

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (client.writeTo (payload, strlen (payload), to), static_cast<ssize_t> (strlen (payload)))
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_completions == 1);
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (payload)));
        _op = nullptr;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_result == -ECANCELED);
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().unregisterBufferRing (0), 0) << join::lastError.message ();

    LocalMem::SlabAllocator<4, 64> small;
    ASSERT_EQ (SqpollProactorThread::proactor ().registerBufferRing (1, small), 0) << join::lastError.message ();

    _completions = 0;
    msg.msg_namelen = sizeof (name);
    _readOp = IoOperation::makeRecvmsgMulti (_datagramDescriptor, 1, &msg, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    int fd = ::memfd_create ("asyncRecvmsgMulti", MFD_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);

    _memDescriptor.handle (fd);
    _readOp = IoOperation::makeRecvmsgMulti (_memDescriptor, 1, &msg, 0, this);

    if (SqpollProactorThread::proactor ().submit (_readOp, true, true) == 0)
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result < 0;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (::close (fd), 0) << strerror (errno);

    LocalMem::SlabAllocator<1, sizeof (_buf)> single;
    ASSERT_EQ (SqpollProactorThread::proactor ().registerBufferRing (2, single), 0) << join::lastError.message ();

    int first[2], second[2];
    ASSERT_EQ (::socketpair (AF_UNIX, SOCK_STREAM, 0, first), 0) << strerror (errno);
    ASSERT_EQ (::socketpair (AF_UNIX, SOCK_DGRAM, 0, second), 0) << strerror (errno);
    ASSERT_EQ (::write (first[1], "one", 3), 3) << strerror (errno);
    ASSERT_EQ (::write (second[1], "two", 3), 3) << strerror (errno);

    IoDescriptor firstDescriptor, secondDescriptor;
    firstDescriptor.handle (first[0]);
    secondDescriptor.handle (second[0]);

    sockaddr_storage spareName = {};
    iovec spareIov = {};
    msghdr spareMsg = {};
    spareMsg.msg_name = &spareName;
    spareMsg.msg_namelen = sizeof (spareName);
    spareMsg.msg_iov = &spareIov;
    spareMsg.msg_iovlen = 1;

    _spareResult = 0;
    _readOp = IoOperation::makeRecvMulti (firstDescriptor, 2, 0, this);
    _spareOp = IoOperation::makeRecvmsgMulti (secondDescriptor, 2, &spareMsg, 0, this);

    SqpollProactor::InvokeHandler fn = [] () {
        SqpollProactorThread::proactor ().submit (_readOp);
        return SqpollProactorThread::proactor ().submit (_spareOp, true);
    };
    ASSERT_EQ (SqpollProactorThread::proactor ().invoke (&fn), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _spareResult == -ENOBUFS;
        }));
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().detach (firstDescriptor), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::proactor ().detach (secondDescriptor), 0) << join::lastError.message ();
    ASSERT_EQ (::close (first[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (first[1]), 0) << strerror (errno);
    ASSERT_EQ (::close (second[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (second[1]), 0) << strerror (errno);
    ASSERT_EQ (SqpollProactorThread::proactor ().unregisterBufferRing (2), 0) << join::lastError.message ();

    ASSERT_EQ (SqpollProactorThread::proactor ().unregisterBufferRing (1), 0) << join::lastError.message ();
}

/**
 * @brief Test async send.
 */
TEST_F (SqpollProactorTest, asyncSend)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    const char* msg = "asyncSend";
    _writeOp = IoOperation::makeSend (_serverDescriptor, msg, strlen (msg), 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result > 0;
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (msg)));
        _op = nullptr;
        _result = 0;
    }

    char rbuf[256] = {};
    ASSERT_EQ (_client.readExactly (rbuf, strlen (msg), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (rbuf, strlen (msg)), msg);

    int fds[2];
    ASSERT_EQ (::socketpair (AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fds), 0) << strerror (errno);

    char chunk[4096] = {};
    while (::send (fds[0], chunk, sizeof (chunk), 0) > 0)
    {
    }
    while (::send (fds[0], chunk, 1, 0) > 0)
    {
    }

    IoDescriptor fullDescriptor;
    fullDescriptor.handle (fds[0]);
    _writeOp = IoOperation::makeSend (fullDescriptor, "tail", 4, 0, this);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    while (::recv (fds[1], chunk, sizeof (chunk), 0) > 0)
    {
    }

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result == 4;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().detach (fullDescriptor), 0) << join::lastError.message ();
    ASSERT_EQ (::close (fds[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (fds[1]), 0) << strerror (errno);
}

/**
 * @brief Test async zero-copy send.
 */
TEST_F (SqpollProactorTest, asyncSendZc)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    const char* msg = "asyncSendZc";
    _writeOp = IoOperation::makeSendZc (_serverDescriptor, msg, strlen (msg), 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_writeOp, 10s, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result > 0;
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (msg)));
        ASSERT_EQ (_writeOp.timer, 0);
        _op = nullptr;
        _result = 0;
    }

    char rbuf[256] = {};
    ASSERT_EQ (_client.readExactly (rbuf, strlen (msg), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (rbuf, strlen (msg)), msg);

    char* regbuf = FixedProactorThread::proactor ().fixedBuffer ().acquire (sizeof (_buf));
    ASSERT_NE (regbuf, nullptr) << join::lastError.message ();
    ::memcpy (regbuf, msg, strlen (msg));

    _writeOp = IoOperation::makeSendZc (_serverDescriptor, regbuf, strlen (msg), 0, this);
    ASSERT_EQ (FixedProactorThread::proactor ().submit (_writeOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_writeOp && _result > 0;
        }));
        ASSERT_EQ (_result, static_cast<int> (strlen (msg)));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (_client.readExactly (rbuf, strlen (msg), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (rbuf, strlen (msg)), msg);

    FixedProactorThread::proactor ().fixedBuffer ().release (regbuf);
}

/**
 * @brief Test async recv.
 */
TEST_F (SqpollProactorTest, asyncRecv)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makeRecv (_serverDescriptor, _buf, sizeof (_buf), 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("asyncRecv", strlen ("asyncRecv"), _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result > 0;
        }));
        ASSERT_EQ (std::string (_buf, _result), "asyncRecv");
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test multishot receive.
 */
TEST_F (SqpollProactorTest, asyncRecvMulti)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makeRecvMulti (_serverDescriptor, 1, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), -1);

    LocalMem::SlabAllocator<4, sizeof (_buf)> arena;
    ASSERT_EQ (SqpollProactorThread::proactor ().registerBufferRing (0, arena), 0) << join::lastError.message ();

    _completions = 0;
    _readOp = IoOperation::makeRecvMulti (_serverDescriptor, 0, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();

    const char* msg = "asyncRecvMulti";

    for (int i = 0; i < 2; ++i)
    {
        ASSERT_EQ (_client.writeExactly (msg, strlen (msg), _timeout), 0) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
                return (_op == &_readOp) && (_completions == (i + 1));
            }));
            ASSERT_EQ (_result, static_cast<int> (strlen (msg)));
            ASSERT_EQ (std::string (_buf, _result), msg);
        }
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().unregisterBufferRing (0), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }

    struct Drainer : public CompletionHandler
    {
        void onComplete (IoOperation& op, [[maybe_unused]] int result) override
        {
            char data[3] = {};
            ::recv (op.descriptor->handle (), data, sizeof (data), MSG_DONTWAIT | MSG_PEEK);

            if (::memcmp (data, "one", sizeof (data)) == 0)
            {
                ::recv (op.descriptor->handle (), data, sizeof (data), MSG_DONTWAIT);
            }

            ScopedLock<Mutex> lock (_mut);
            drained = true;
            _cond.signal ();
        }

        bool drained = false;
    } drainer;

    _spareOp = IoOperation::makePoll (_serverDescriptor, POLLIN, &drainer);
    _readOp = IoOperation::makeRecvMulti (_serverDescriptor, 0, 0, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_spareOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly ("one", 3, _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return drainer.drained || ((_op == &_readOp) && (_result == 3));
        }));
    }

    ASSERT_EQ (_client.writeExactly ("three", 5, _timeout), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return (_op == &_readOp) && (_result == 5);
        }));
        ASSERT_EQ (std::string (_buf, 5), "three");
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }

    int fd = ::memfd_create ("asyncRecvMulti", MFD_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);

    _memDescriptor.handle (fd);
    _readOp = IoOperation::makeRecvMulti (_memDescriptor, 0, 0, this);

    if (SqpollProactorThread::proactor ().submit (_readOp, true, true) == 0)
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result < 0;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (::close (fd), 0) << strerror (errno);

    LocalMem::SlabAllocator<1, sizeof (_buf)> single;
    ASSERT_EQ (SqpollProactorThread::proactor ().registerBufferRing (1, single), 0) << join::lastError.message ();

    int first[2], second[2];
    ASSERT_EQ (::socketpair (AF_UNIX, SOCK_STREAM, 0, first), 0) << strerror (errno);
    ASSERT_EQ (::socketpair (AF_UNIX, SOCK_STREAM, 0, second), 0) << strerror (errno);
    ASSERT_EQ (::write (first[1], "one", 3), 3) << strerror (errno);
    ASSERT_EQ (::write (second[1], "two", 3), 3) << strerror (errno);

    IoDescriptor firstDescriptor, secondDescriptor;
    firstDescriptor.handle (first[0]);
    secondDescriptor.handle (second[0]);

    _spareResult = 0;
    _readOp = IoOperation::makeRecvMulti (firstDescriptor, 1, 0, this);
    _spareOp = IoOperation::makeRecvMulti (secondDescriptor, 1, 0, this);

    SqpollProactor::InvokeHandler fn = [] () {
        SqpollProactorThread::proactor ().submit (_readOp);
        return SqpollProactorThread::proactor ().submit (_spareOp, true);
    };
    ASSERT_EQ (SqpollProactorThread::proactor ().invoke (&fn), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _spareResult == -ENOBUFS;
        }));
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_readOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().detach (firstDescriptor), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::proactor ().detach (secondDescriptor), 0) << join::lastError.message ();
    ASSERT_EQ (::close (first[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (first[1]), 0) << strerror (errno);
    ASSERT_EQ (::close (second[0]), 0) << strerror (errno);
    ASSERT_EQ (::close (second[1]), 0) << strerror (errno);
    ASSERT_EQ (SqpollProactorThread::proactor ().unregisterBufferRing (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::proactor ().unregisterBufferRing (0), 0) << join::lastError.message ();
}

/**
 * @brief Test onClose.
 */
TEST_F (SqpollProactorTest, onClose)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    ASSERT_EQ (SqpollProactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::affinity (), 0);
    ASSERT_EQ (SqpollProactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (SqpollProactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (SqpollProactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (SqpollProactorThread::handle (), 0);

    char spare[16] = {};
    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    _spareOp = IoOperation::makeRead (_serverDescriptor, spare, sizeof (spare), this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_spareOp, true, true), 0) << join::lastError.message ();
    _client.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _completions >= 2 && _result == 0;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().detach (_serverDescriptor), 0) << join::lastError.message ();

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makePoll (_serverDescriptor, POLLIN, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    _client.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result > 0;
        }));
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test onError.
 */
TEST_F (SqpollProactorTest, onError)
{
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    ASSERT_EQ (SqpollProactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::affinity (), 0);
    ASSERT_EQ (SqpollProactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (SqpollProactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (SqpollProactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (SqpollProactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (SqpollProactorThread::handle (), 0);

    _readOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    linger sl{.l_onoff = 1, .l_linger = 0};
    ASSERT_EQ (setsockopt (_client.handle (), SOL_SOCKET, SO_LINGER, &sl, sizeof (sl)), 0) << strerror (errno);
    _client.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && _result == -ECONNRESET;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (SqpollProactorThread::proactor ().detach (_serverDescriptor), 0) << join::lastError.message ();

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _readOp = IoOperation::makePoll (_serverDescriptor, POLLIN, this);

    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_readOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (setsockopt (_client.handle (), SOL_SOCKET, SO_LINGER, &sl, sizeof (sl)), 0) << strerror (errno);
    _client.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_readOp && ((_result & POLLERR) != 0);
        }));
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief Test resubmission from handler.
 */
TEST_F (SqpollProactorTest, resubmit)
{
    const char* msg = "resubmit";

    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();
    _serverDescriptor.handle (_server.handle ());

    _resubmits = 1;
    _resubmitted = 0;
    _rejected = 0;

    _resubmitOp = IoOperation::makeRead (_serverDescriptor, _buf, sizeof (_buf), this);
    ASSERT_EQ (SqpollProactorThread::proactor ().submit (_resubmitOp, true, true), 0) << join::lastError.message ();
    ASSERT_EQ (_client.writeExactly (msg, strlen (msg)), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_resubmitOp && _result > 0;
        }));
        _op = nullptr;
        _result = 0;
    }

    ASSERT_EQ (_resubmitted, 0);
    ASSERT_EQ (_rejected, -1);

    ASSERT_EQ (SqpollProactorThread::proactor ().cancel (_resubmitOp, true, true), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _op == &_resubmitOp && _result == -ECANCELED;
        }));
        _op = nullptr;
        _result = 0;
    }
}

/**
 * @brief main function.
 */
int main (int argc, char** argv)
{
    join::Rdtsc::calibrate ();
    testing::InitGoogleTest (&argc, argv);
    return RUN_ALL_TESTS ();
}
