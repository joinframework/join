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
#include <join/async_acceptor.hpp>
#include <join/condition.hpp>
#include <join/proactor.hpp>
#include <join/thread.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <algorithm>
#include <chrono>
#include <vector>

// C.
#include <sys/socket.h>
#include <unistd.h>

using namespace std::chrono_literals;

using join::Errc;
using join::Mutex;
using join::Condition;
using join::ScopedLock;
using join::UnixStream;
using join::Thread;
using join::Proactor;
using join::ProactorThread;
using join::LocalMem;

/**
 * @brief Class used to test the unix asynchronous stream socket API.
 */
class UnixAsyncStreamSocket : public ::testing::Test
{
protected:
    /**
     * @brief Sets up the test fixture.
     */
    void SetUp () override
    {
        ASSERT_EQ (_server.create (_serverpath), 0) << join::lastError.message ();
        ASSERT_EQ (_server.asyncAccept (onEchoAccept), 0) << join::lastError.message ();

        ScopedLock<Mutex> lock (_mut);

        _code = {};
        _completions = 0;
        _more = false;
        _transferred = 0;
        _rearms = 0;
    }

    /**
     * @brief Tears down the test suite.
     */
    static void TearDownTestSuite ()
    {
        ::unlink (_serverpath.c_str ());
        ::unlink (_clientpath.c_str ());
        ::unlink (_stallpath.c_str ());
    }

    /**
     * @brief Tears down the test fixture.
     */
    void TearDown () override
    {
        _server.close ();
        peer ().close ();
    }

    /**
     * @brief get the socket accepted by the echo server.
     * @return the socket accepted by the echo server.
     */
    static UnixStream::AsyncSocket& peer ()
    {
        static UnixStream::AsyncSocket sock;
        return sock;
    }

    /**
     * @brief receive the data to send back.
     * @param ec error reported by the socket.
     * @param data buffer holding the data received.
     * @param size number of bytes read.
     * @param more true if the read stays armed.
     */
    static void onEchoRead (const std::error_code& ec, [[maybe_unused]] const char* data, size_t size,
                            [[maybe_unused]] bool more)
    {
        if (!ec)
        {
            peer ().asyncWrite (onEchoWrite, _echobuf, size);
        }
    }

    /**
     * @brief send back the data received by the echo server.
     * @param ec error reported by the socket.
     * @param size number of bytes written.
     */
    static void onEchoWrite (const std::error_code& ec, [[maybe_unused]] size_t size)
    {
        if (!ec)
        {
            peer ().asyncRead (onEchoRead, _echobuf, sizeof (_echobuf));
        }
    }

    /**
     * @brief adopt the socket accepted by the echo server.
     * @param sock accepted socket.
     * @param ec error reported by the acceptor.
     * @param more true if the acceptation stays armed.
     */
    static void onEchoAccept (UnixStream::Socket&& sock, const std::error_code& ec, [[maybe_unused]] bool more)
    {
        if (!ec)
        {
            peer () = UnixStream::AsyncSocket (std::move (sock));
            peer ().asyncRead (onEchoRead, _echobuf, sizeof (_echobuf));
        }
    }

    /**
     * @brief handler resubmitting a write from within itself.
     * @param ec error reported by the socket.
     * @param size number of bytes written.
     */
    static void onWrite (const std::error_code& ec, size_t size)
    {
        if (!ec && (_rearms > 0))
        {
            --_rearms;
            _current->asyncWrite (onWrite, "two", 3);
        }

        ScopedLock<Mutex> lock (_mut);

        _code = ec;
        _transferred = size;
        ++_completions;
        _cond.signal ();
    }

    /**
     * @brief handler retrying the connection from within itself.
     * @param ec error reported by the socket.
     */
    static void onConnect (const std::error_code& ec)
    {
        if (ec && (_rearms > 0))
        {
            --_rearms;
            _current->asyncConnect (onConnect, _serverpath);
        }

        ScopedLock<Mutex> lock (_mut);

        _code = ec;
        ++_completions;
        _cond.signal ();
    }

    /**
     * @brief report a multishot completion to the test thread.
     * @param ec error reported by the socket.
     * @param data buffer holding the data received.
     * @param size number of bytes read.
     * @param more true if the read stays armed.
     */
    static void onReportMulti (const std::error_code& ec, const char* data, size_t size, bool more)
    {
        ScopedLock<Mutex> lock (_mut);

        if (!ec && (size <= sizeof (_buf)))
        {
            ::memcpy (_buf, data, size);
        }

        _code = ec;
        _transferred = size;
        _more = more;
        ++_completions;
        _cond.signal ();
    }

    /**
     * @brief handler resubmitting a read from within itself.
     * @param ec error reported by the socket.
     * @param data buffer holding the data received.
     * @param size number of bytes read.
     * @param more true if the read stays armed.
     */
    static void onRead (const std::error_code& ec, [[maybe_unused]] const char* data, size_t size,
                        [[maybe_unused]] bool more)
    {
        if (!ec && (_rearms > 0))
        {
            --_rearms;
            _current->asyncRead (onRead, _buf, sizeof (_buf));
        }

        ScopedLock<Mutex> lock (_mut);

        _code = ec;
        _transferred = size;
        ++_completions;
        _cond.signal ();
    }

    /// echo server.
    UnixStream::AsyncAcceptor _server;

    /**
     * @brief report a wait completion to the test thread.
     * @param ec error reported by the socket.
     * @param more true if the wait stays armed.
     */
    static void onReportWait (const std::error_code& ec, bool more)
    {
        ScopedLock<Mutex> lock (_mut);

        _code = ec;
        _more = more;
        ++_completions;
        _cond.signal ();
    }

    /// condition mutex.
    static Mutex _mut;

    /// condition variable.
    static Condition _cond;

    /// last reported error.
    static std::error_code _code;

    /// number of completions reported.
    static int _completions;

    /// number of bytes reported by the last completion.
    static size_t _transferred;

    /// read buffer.
    static char _buf[1024];

    /// last reported multishot state.
    static bool _more;

    /// buffer used by the echo server.
    static char _echobuf[1024];

    /// socket used by the resubmitting handler.
    static UnixStream::AsyncSocket* _current;

    /// number of resubmissions left to perform from the read handler.
    static int _rearms;

    /// path.
    static const std::string _serverpath;
    static const std::string _clientpath;
    static const std::string _stallpath;

    /// timeout.
    static const std::chrono::milliseconds _timeout;
};

Mutex UnixAsyncStreamSocket::_mut;
Condition UnixAsyncStreamSocket::_cond;
std::error_code UnixAsyncStreamSocket::_code;
int UnixAsyncStreamSocket::_completions = 0;
size_t UnixAsyncStreamSocket::_transferred = 0;
char UnixAsyncStreamSocket::_buf[1024] = {};
bool UnixAsyncStreamSocket::_more = false;
char UnixAsyncStreamSocket::_echobuf[1024] = {};
UnixStream::AsyncSocket* UnixAsyncStreamSocket::_current = nullptr;
int UnixAsyncStreamSocket::_rearms = 0;
const std::string UnixAsyncStreamSocket::_serverpath = "/tmp/unixasyncserver_test.sock";
const std::string UnixAsyncStreamSocket::_clientpath = "/tmp/unixasyncclient_test.sock";
const std::string UnixAsyncStreamSocket::_stallpath = "/tmp/unixasyncstall_test.sock";
const std::chrono::milliseconds UnixAsyncStreamSocket::_timeout{1000};

/**
 * @brief Test move.
 */
TEST_F (UnixAsyncStreamSocket, move)
{
    UnixStream::AsyncSocket client1, client3;

    ASSERT_EQ (client1.asyncConnect (onConnect, _serverpath), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    UnixStream::AsyncSocket client2 (std::move (client1));
    ASSERT_TRUE (client2.connected ());
    ASSERT_FALSE (client1.opened ());

    ASSERT_EQ (client1.asyncRead (nullptr, _buf, sizeof (_buf)), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);
    ASSERT_EQ (client1.asyncWrite (nullptr, "one", 3), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);
    ASSERT_EQ (client1.open (), 0) << join::lastError.message ();
    ssize_t index = client1.asyncWait (nullptr, true, false);
    ASSERT_NE (index, -1) << join::lastError.message ();
    ASSERT_EQ (client1.cancel (static_cast<size_t> (index)), 0) << join::lastError.message ();
    ASSERT_EQ (client1.cancel (static_cast<size_t> (index)), 0) << join::lastError.message ();
    ASSERT_EQ (client1.cancelConnect (), 0) << join::lastError.message ();

    ASSERT_NE (client2.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();

    client3 = std::move (client2);

    ASSERT_TRUE (client3.connected ());
    ASSERT_FALSE (client2.opened ());

    ASSERT_NE (client3.asyncWrite (nullptr, "hello", 5), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, 5u);
        ASSERT_EQ (std::string (_buf, 5), "hello");
    }

    client3.close ();

    UnixStream::Acceptor timedAcceptor;
    UnixStream::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create (_stallpath), 0) << join::lastError.message ();
    if (timedSock.connect (_stallpath) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    UnixStream::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    UnixStream::AsyncSocket timed (std::move (timedSock));

    ASSERT_NE (timed.asyncRead (onRead, _buf, sizeof (_buf), 50ms), -1) << join::lastError.message ();

    UnixStream::AsyncSocket target (std::move (timed));
    ASSERT_FALSE (timed.opened ());

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
    }

    target.close ();
}

/**
 * @brief Test destruction without closing the socket.
 */
TEST_F (UnixAsyncStreamSocket, destroy)
{
    UnixStream::Acceptor acceptor;

    ASSERT_EQ (acceptor.create (_stallpath), 0) << join::lastError.message ();

    for (int i = 0; i < 100; ++i)
    {
        UnixStream::Socket sock;

        if (sock.connect (_stallpath) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        UnixStream::AsyncSocket client (std::move (sock));

        ASSERT_NE (client.asyncWait (nullptr, false, true), -1) << join::lastError.message ();
    }
}

/**
 * @brief Test open method.
 */
TEST_F (UnixAsyncStreamSocket, open)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.open (), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);
    client.close ();
}

/**
 * @brief Test close method.
 */
TEST_F (UnixAsyncStreamSocket, close)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_TRUE (client.opened ());
    client.close ();
    ASSERT_FALSE (client.opened ());
}

/**
 * @brief Test asyncWait method.
 */
TEST_F (UnixAsyncStreamSocket, asyncWait)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.asyncWait (nullptr, true, false), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();

    ASSERT_EQ (client.asyncWait (nullptr, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);
    ASSERT_EQ (client.asyncWait (nullptr, false, false), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    ASSERT_NE (client.asyncWait (onReportWait, true, false), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_EQ (_code, Errc::ConnectionClosed);
        ASSERT_FALSE (_more);
    }

    client.close ();

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_NE (client.asyncWait (onReportWait, false, true), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_FALSE (_more);
    }

    ASSERT_NE (client.asyncWait (onReportWait, true, false), -1) << join::lastError.message ();
    ASSERT_NE (client.asyncWrite (nullptr, "hello", 5), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 4;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_FALSE (_more);
    }

    ASSERT_EQ (::recv (client.handle (), _buf, sizeof (_buf), 0), 5) << strerror (errno);
    ASSERT_EQ (std::string (_buf, 5), "hello");

    for (size_t i = 0; i < UnixStream::AsyncSocket::_opCount; ++i)
    {
        ASSERT_NE (client.asyncWait (nullptr, true, false), -1) << join::lastError.message ();
    }

    ASSERT_EQ (client.asyncWait (nullptr, true, false), -1);
    ASSERT_EQ (join::lastError, Errc::OutOfMemory);

    for (size_t i = 0; i < UnixStream::AsyncSocket::_opCount; ++i)
    {
        ASSERT_EQ (client.cancel (i), 0) << join::lastError.message ();
    }

    ASSERT_NE (client.asyncWait (onReportWait, true, false), -1) << join::lastError.message ();

    peer ().close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 5;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_FALSE (_more);
    }

    client.close ();

    UnixStream::Acceptor timedAcceptor;
    UnixStream::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create (_stallpath), 0) << join::lastError.message ();
    if (timedSock.connect (_stallpath) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    UnixStream::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    UnixStream::AsyncSocket timed (std::move (timedSock));

    ASSERT_NE (timed.asyncWait (onReportWait, true, false, 10ms), -1) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
        ASSERT_FALSE (_more);
        _code = {};
    }

    ASSERT_NE (timed.asyncWait (onReportWait, true, false, std::chrono::steady_clock::now () - 1s), -1)
        << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
    }

    ASSERT_NE (timed.asyncWait (onReportWait, false, true, 10s), -1) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return !_code;
        }));
    }

    timed.close ();
}

/**
 * @brief Test asyncWaitMulti method.
 */
TEST_F (UnixAsyncStreamSocket, asyncWaitMulti)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.asyncWaitMulti (nullptr, true, false), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (client.asyncWaitMulti (nullptr, true, true), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);
    ASSERT_EQ (client.asyncWaitMulti (nullptr, false, false), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    ssize_t index = client.asyncWaitMulti (onReportWait, true, false);
    ASSERT_NE (index, -1) << join::lastError.message ();

    for (int i = 2; i <= 3; ++i)
    {
        ASSERT_NE (client.asyncWrite (nullptr, "hello", 5), -1) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&client, i] () {
                return (_completions >= i) && (client.canRead () >= 5);
            }));
            ASSERT_FALSE (_code) << _code.message ();
            ASSERT_TRUE (_more);
        }

        ASSERT_EQ (::recv (client.handle (), _buf, sizeof (_buf), 0), 5) << strerror (errno);
    }

    ASSERT_EQ (client.cancel (static_cast<size_t> (index)), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::operation_canceled;
        }));
        ASSERT_FALSE (_more);
    }

    int completions = 0;

    {
        ScopedLock<Mutex> lock (_mut);
        _code = {};
        _more = true;
        completions = _completions;
    }

    _current = new UnixStream::AsyncSocket (std::move (client));
    ASSERT_NE (_current->asyncWaitMulti (
                   [] (const std::error_code& ec, bool more) {
                       if (!more)
                       {
                           delete _current;
                           _current = nullptr;
                       }

                       onReportWait (ec, more);
                   },
                   true, false),
               -1)
        << join::lastError.message ();
    ASSERT_EQ (::shutdown (_current->handle (), SHUT_WR), 0) << strerror (errno);
    peer ().close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [completions] () {
            return (_completions > completions) && !_more;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        const int last = _completions;
        ASSERT_FALSE (_cond.timedWait (lock, std::chrono::milliseconds (100), [last] () {
            return _completions > last;
        }));
    }
}

/**
 * @brief Test cancel method.
 */
TEST_F (UnixAsyncStreamSocket, cancel)
{
    {
        UnixStream::AsyncSocket client;

        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();
        ASSERT_EQ (client.cancel (UnixStream::AsyncSocket::_slotCount), -1);
        ASSERT_EQ (join::lastError, Errc::InvalidParam);

        ASSERT_EQ (client.asyncConnect (
                       [] (const std::error_code& ec) {
                           ScopedLock<Mutex> lock (_mut);
                           _code = ec;
                           ++_completions;
                           _cond.signal ();
                       },
                       _serverpath),
                   0)
            << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 1;
            }));
            ASSERT_FALSE (_code) << _code.message ();
        }

        ssize_t index = client.asyncWait (onReportWait, true, false);
        ASSERT_NE (index, -1) << join::lastError.message ();

        ASSERT_EQ (client.cancel (static_cast<size_t> (index)), 0) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 2;
            }));
            ASSERT_EQ (_code, std::errc::operation_canceled);
            ASSERT_FALSE (_more);
        }

        client.close ();
    }

    {
        ScopedLock<Mutex> lock (_mut);
        _code = {};
        _completions = 0;
        _more = false;
        _transferred = 0;
    }

    {
        UnixStream::AsyncSocket client;

        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();

        ASSERT_EQ (client.asyncConnect (
                       [] (const std::error_code& ec) {
                           ScopedLock<Mutex> lock (_mut);
                           _code = ec;
                           ++_completions;
                           _cond.signal ();
                       },
                       _serverpath),
                   0)
            << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 1;
            }));
            ASSERT_FALSE (_code) << _code.message ();
        }

        ssize_t index = client.asyncRead (
            [] (const std::error_code& ec, [[maybe_unused]] const char* data, size_t size, [[maybe_unused]] bool more) {
                ScopedLock<Mutex> lock (_mut);
                _code = ec;
                _transferred = size;
                ++_completions;
                _cond.signal ();
            },
            _buf, sizeof (_buf));
        ASSERT_NE (index, -1) << join::lastError.message ();

        ASSERT_EQ (client.cancel (static_cast<size_t> (index)), 0) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 2;
            }));
            ASSERT_EQ (_code, std::errc::operation_canceled);
        }

        client.close ();
    }

    {
        ScopedLock<Mutex> lock (_mut);
        _code = {};
        _completions = 0;
        _more = false;
        _transferred = 0;
    }

    {
        UnixStream::AsyncSocket client;

        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();
        ASSERT_EQ (client.open (), 0) << join::lastError.message ();
        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();
        client.close ();

        UnixStream::Acceptor stall;
        UnixStream::AsyncSocket sender;

        ASSERT_EQ (stall.create (_stallpath), 0) << join::lastError.message ();

        ASSERT_EQ (sender.asyncConnect (
                       [] (const std::error_code& ec) {
                           ScopedLock<Mutex> lock (_mut);
                           _code = ec;
                           ++_completions;
                           _cond.signal ();
                       },
                       _stallpath),
                   0)
            << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 1;
            }));
            ASSERT_FALSE (_code) << _code.message ();
        }

        UnixStream::Socket peer = stall.accept ();
        ASSERT_TRUE (peer.connected ());

        ASSERT_EQ (sender.setOption (UnixStream::Socket::SndBuffer, 4096), 0) << join::lastError.message ();
        ASSERT_EQ (peer.setOption (UnixStream::Socket::RcvBuffer, 4096), 0) << join::lastError.message ();

        int filled = 0;
        while ((filled < 4096) && (::write (sender.handle (), _buf, sizeof (_buf)) != -1))
        {
            ++filled;
        }

        ASSERT_LT (filled, 4096);

        ssize_t index = sender.asyncWrite (onWrite, _buf, sizeof (_buf));
        ASSERT_NE (index, -1) << join::lastError.message ();

        ASSERT_EQ (sender.asyncConnect (nullptr, _stallpath), -1);
        ASSERT_EQ (join::lastError, Errc::InUse);

        ASSERT_EQ (sender.cancel (static_cast<size_t> (index)), 0) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 2;
            }));
            ASSERT_EQ (_code, std::errc::operation_canceled);
        }

        ASSERT_NE (sender.asyncWrite (nullptr, _buf, sizeof (_buf)), -1) << join::lastError.message ();

        sender.close ();
        peer.close ();
        stall.close ();
    }
}

/**
 * @brief Test localEndpoint method.
 */
TEST_F (UnixAsyncStreamSocket, localEndpoint)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.localEndpoint (), UnixStream::Endpoint{});
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.bind (_clientpath), 0) << join::lastError.message ();
    ASSERT_EQ (client.localEndpoint (), UnixStream::Endpoint (_clientpath));
    client.close ();
}

/**
 * @brief Test opened method.
 */
TEST_F (UnixAsyncStreamSocket, opened)
{
    UnixStream::AsyncSocket client;

    ASSERT_FALSE (client.opened ());
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_TRUE (client.opened ());
    client.close ();
    ASSERT_FALSE (client.opened ());
}

/**
 * @brief Test family method.
 */
TEST_F (UnixAsyncStreamSocket, family)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.family (), AF_UNIX);
    client.close ();
}

/**
 * @brief Test type method.
 */
TEST_F (UnixAsyncStreamSocket, type)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.type (), SOCK_STREAM);
    client.close ();
}

/**
 * @brief Test protocol method.
 */
TEST_F (UnixAsyncStreamSocket, protocol)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.protocol (), 0);
    client.close ();
}

/**
 * @brief Test handle method.
 */
TEST_F (UnixAsyncStreamSocket, handle)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.handle (), -1);
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_GT (client.handle (), -1);
    client.close ();
    ASSERT_EQ (client.handle (), -1);
}

/**
 * @brief Test bind method.
 */
TEST_F (UnixAsyncStreamSocket, bind)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.bind (_clientpath), 0) << join::lastError.message ();
    client.close ();
}

/**
 * @brief Test bindToDevice method.
 */
TEST_F (UnixAsyncStreamSocket, bindToDevice)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.bindToDevice (_clientpath), -1);
    client.close ();
}

/**
 * @brief Test canRead method.
 */
TEST_F (UnixAsyncStreamSocket, canRead)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.canRead (), -1);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
    }

    ASSERT_EQ (client.canRead (), 0);
    client.close ();
}

/**
 * @brief Test cancelConnect method.
 */
TEST_F (UnixAsyncStreamSocket, cancelConnect)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.cancelConnect (), 0) << join::lastError.message ();
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.cancelConnect (), 0) << join::lastError.message ();
    client.close ();

    ASSERT_EQ (client.asyncConnect (onConnect, _serverpath), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_TRUE (client.connected ());
    ASSERT_EQ (client.cancelConnect (), 0) << join::lastError.message ();

    client.close ();
}

/**
 * @brief Test asyncReadMulti method.
 */
TEST_F (UnixAsyncStreamSocket, asyncReadMulti)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.asyncReadMulti (nullptr, 0), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (onConnect, _serverpath), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    LocalMem::SlabAllocator<4, sizeof (_buf)> arena;
    ASSERT_EQ (client.registerBufferRing (0, arena), 0) << join::lastError.message ();

    ssize_t index = client.asyncReadMulti (onReportMulti, 0);
    ASSERT_NE (index, -1) << join::lastError.message ();

    for (int i = 2; i <= 3; ++i)
    {
        ASSERT_NE (client.asyncWrite (nullptr, "hello", 5), -1) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [i] () {
                return _completions >= i;
            }));
            ASSERT_FALSE (_code) << _code.message ();
            ASSERT_EQ (_transferred, 5u);
            ASSERT_EQ (std::string (_buf, 5), "hello");
            ASSERT_TRUE (_more);
        }
    }

    ASSERT_EQ (client.cancel (static_cast<size_t> (index)), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 4;
        }));
        ASSERT_EQ (_code, std::errc::operation_canceled);
        ASSERT_FALSE (_more);
    }

    for (size_t i = 0; i < UnixStream::AsyncSocket::_opCount; ++i)
    {
        ASSERT_NE (client.asyncReadMulti (nullptr, 0), -1) << join::lastError.message ();
    }

    ASSERT_EQ (client.asyncReadMulti (nullptr, 0), -1);
    ASSERT_EQ (join::lastError, Errc::OutOfMemory);

    client.close ();

    ASSERT_EQ (client.unregisterBufferRing (0), 0) << join::lastError.message ();
}

/**
 * @brief Test setOption method.
 */
TEST_F (UnixAsyncStreamSocket, setOption)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.setOption (UnixStream::Socket::RcvBuffer, 1500), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.setOption (UnixStream::Socket::KeepAlive, 1), 0) << join::lastError.message ();
    client.close ();
}

/**
 * @brief Test asyncConnect method.
 */
TEST_F (UnixAsyncStreamSocket, asyncConnect)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   "/tmp/unixasyncmissing_test.sock"),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_TRUE (_code);
    }

    ASSERT_FALSE (client.connecting ());
    ASSERT_FALSE (client.connected ());
    ASSERT_FALSE (client.opened ());

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_TRUE (client.connected ());
    ASSERT_EQ (client.remoteEndpoint (), UnixStream::Endpoint (_serverpath));
    client.close ();

    UnixStream::AsyncSocket retry;

    _current = &retry;
    _rearms = 1;

    ASSERT_EQ (retry.asyncConnect (onConnect, "/tmp/unixasyncmissing_test.sock"), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 4;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_TRUE (retry.connected ());

    retry.close ();
    _current = nullptr;

    UnixStream::AsyncSocket timed;

    {
        ScopedLock<Mutex> lock (_mut);
        _completions = 0;
    }

    ASSERT_EQ (timed.asyncConnect (onConnect, _serverpath, 10s), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_TRUE (timed.connected ());
    timed.close ();
}

/**
 * @brief Test asyncDisconnect method.
 */
TEST_F (UnixAsyncStreamSocket, asyncDisconnect)
{
    UnixStream::AsyncSocket client;
    UnixStream::Acceptor acceptor;
    char tmp[16] = {};

    ASSERT_EQ (client.asyncDisconnect (onConnect), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (acceptor.create (_stallpath), 0) << join::lastError.message ();

    {
        UnixStream::Socket sock;

        if (sock.connect (_stallpath) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = UnixStream::AsyncSocket (std::move (sock));
    }

    UnixStream::Socket remote = acceptor.accept ();
    ASSERT_TRUE (remote.connected ()) << join::lastError.message ();

    ASSERT_NE (client.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();
    ASSERT_EQ (client.asyncDisconnect (onConnect), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);
    ASSERT_EQ (remote.writeExactly ("first", 5), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_NE (client.asyncWrite (onWrite, "hello", 5), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (remote.writeExactly ("ignored", 7), 0) << join::lastError.message ();
    ASSERT_EQ (client.asyncDisconnect (onConnect, 10s), 0) << join::lastError.message ();
    ASSERT_EQ (remote.readExactly (tmp, 5, _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (std::string (tmp, 5), "hello");
    ASSERT_EQ (remote.readExactly (tmp, 1, _timeout), -1);
    ASSERT_EQ (join::lastError, Errc::ConnectionClosed);
    remote.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_FALSE (client.connected ());
    ASSERT_EQ (client.asyncDisconnect (onConnect), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    {
        UnixStream::Socket sock;

        if (sock.connect (_stallpath) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = UnixStream::AsyncSocket (std::move (sock));
    }

    UnixStream::Socket remote2 = acceptor.accept ();
    ASSERT_TRUE (remote2.connected ()) << join::lastError.message ();

    ASSERT_EQ (client.asyncDisconnect (onConnect, 50ms), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 4;
        }));
        ASSERT_EQ (_code, std::errc::timed_out);
    }

    remote2.close ();
    ASSERT_EQ (client.asyncDisconnect (onConnect, 10s), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 5;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }


    client.close ();
}

/**
 * @brief Test asyncRead method.
 */
TEST_F (UnixAsyncStreamSocket, asyncRead)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.asyncRead (nullptr, _buf, sizeof (_buf)), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_NE (
        client.asyncRead (
            [] (const std::error_code& ec, [[maybe_unused]] const char* data, size_t size, [[maybe_unused]] bool more) {
                ScopedLock<Mutex> lock (_mut);
                _code = ec;
                _transferred = size;
                ++_completions;
                _cond.signal ();
            },
            _buf, sizeof (_buf)),
        -1)
        << join::lastError.message ();

    ASSERT_NE (client.asyncWrite (nullptr, "hello", 5), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, 5u);
        ASSERT_EQ (std::string (_buf, 5), "hello");
    }


    ASSERT_EQ (::close (client.handle ()), 0);

    ASSERT_NE (
        client.asyncRead (
            [] (const std::error_code& ec, [[maybe_unused]] const char* data, size_t size, [[maybe_unused]] bool more) {
                ScopedLock<Mutex> lock (_mut);
                _code = ec;
                _transferred = size;
                ++_completions;
                _cond.signal ();
            },
            _buf, sizeof (_buf)),
        -1)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_EQ (_code, std::errc::bad_file_descriptor) << _code.message ();
    }

    client.close ();

    UnixStream::Acceptor timedAcceptor;
    UnixStream::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create (_stallpath), 0) << join::lastError.message ();
    if (timedSock.connect (_stallpath) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    UnixStream::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    UnixStream::AsyncSocket timed (std::move (timedSock));

    ASSERT_NE (timed.asyncRead (onRead, _buf, sizeof (_buf), 10ms), -1) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
        ASSERT_EQ (_transferred, 0u);
        _code = {};
    }

    ASSERT_NE (timed.asyncRead (onRead, _buf, sizeof (_buf), std::chrono::steady_clock::now () - 1s), -1)
        << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
    }

    ASSERT_NE (timed.asyncRead (onRead, _buf, sizeof (_buf), 10s), -1) << join::lastError.message ();
    ASSERT_EQ (timedPeer.writeExactly ("hello", 5), 0) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return !_code && (_transferred == 5u);
        }));
    }

    Proactor::InvokeHandler linkTimed = [&timed] () {
        EXPECT_EQ (timed.asyncRead (nullptr, _buf, sizeof (_buf), std::chrono::steady_clock::now () + 10s, true, true),
                   -1);
        EXPECT_EQ (join::lastError, Errc::InvalidParam);
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&linkTimed), 0) << join::lastError.message ();

    timed.close ();
}

/**
 * @brief Test asyncReadExactly method.
 */
TEST_F (UnixAsyncStreamSocket, asyncReadExactly)
{
    UnixStream::AsyncSocket client;
    UnixStream::Acceptor acceptor;

    ASSERT_EQ (client.asyncReadExactly (onRead, _buf, 10), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (acceptor.create (_stallpath), 0) << join::lastError.message ();

    {
        UnixStream::Socket sock;

        if (sock.connect (_stallpath) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = UnixStream::AsyncSocket (std::move (sock));
    }

    UnixStream::Socket remote = acceptor.accept ();
    ASSERT_TRUE (remote.connected ()) << join::lastError.message ();

    ASSERT_NE (client.asyncReadExactly (onRead, _buf, 10), -1) << join::lastError.message ();
    ASSERT_EQ (remote.writeExactly ("hello", 5), 0) << join::lastError.message ();
    ASSERT_EQ (remote.writeExactly ("world", 5), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, 10u);
        ASSERT_EQ (std::string (_buf, 10), "helloworld");
    }

    ASSERT_NE (client.asyncReadExactly (onRead, _buf, 10), -1) << join::lastError.message ();
    ASSERT_EQ (remote.writeExactly ("abc", 3), 0) << join::lastError.message ();
    remote.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_EQ (_code, Errc::ConnectionClosed);
        ASSERT_EQ (_transferred, 3u);
    }

    {
        UnixStream::Socket sock;

        if (sock.connect (_stallpath) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = UnixStream::AsyncSocket (std::move (sock));
    }

    UnixStream::Socket remote2 = acceptor.accept ();
    ASSERT_TRUE (remote2.connected ()) << join::lastError.message ();

    ASSERT_NE (client.asyncReadExactly (onRead, _buf, 10, 50ms), -1) << join::lastError.message ();
    ASSERT_EQ (remote2.writeExactly ("abc", 3), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_EQ (_code, std::errc::timed_out);
        ASSERT_EQ (_transferred, 3u);
    }

    ASSERT_NE (client.asyncReadExactly (onRead, _buf, 5, std::chrono::steady_clock::now () + 10s), -1)
        << join::lastError.message ();
    ASSERT_EQ (remote2.writeExactly ("hello", 5), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 4;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, 5u);
        ASSERT_EQ (std::string (_buf, 5), "hello");
    }

    for (size_t i = 0; i < UnixStream::AsyncSocket::_opCount; ++i)
    {
        ASSERT_NE (client.asyncReadExactly (nullptr, _buf, sizeof (_buf)), -1) << join::lastError.message ();
    }

    ASSERT_EQ (client.asyncReadExactly (nullptr, _buf, sizeof (_buf)), -1);
    ASSERT_EQ (join::lastError, Errc::OutOfMemory);

    client.close ();
}

/**
 * @brief Test asyncWrite method.
 */
TEST_F (UnixAsyncStreamSocket, asyncWrite)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.asyncWrite (nullptr, "hello", 5), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_NE (client.asyncWrite (
                   [] (const std::error_code& ec, size_t size) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       _transferred = size;
                       ++_completions;
                       _cond.signal ();
                   },
                   "hello", 5),
               -1)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, 5u);
    }

    client.close ();

    UnixStream::Acceptor timedAcceptor;
    UnixStream::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create (_stallpath), 0) << join::lastError.message ();
    if (timedSock.connect (_stallpath) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    UnixStream::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    UnixStream::AsyncSocket timed (std::move (timedSock));

    {
        ScopedLock<Mutex> lock (_mut);
        _code = {};
        _transferred = 0;
    }

    ASSERT_NE (timed.asyncWrite (onWrite, "hello", 5, 10s), -1) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _transferred == 5u;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        _transferred = 0;
    }

    ASSERT_NE (timed.asyncWrite (onWrite, "hello", 5, std::chrono::steady_clock::now () + 10s), -1)
        << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _transferred == 5u;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        _transferred = 0;
    }

    while (::send (timed.handle (), _buf, sizeof (_buf), MSG_DONTWAIT) > 0)
    {
    }

    ASSERT_NE (timed.asyncWrite (onWrite, _buf, sizeof (_buf), 10ms), -1) << join::lastError.message ();
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
    }

    Proactor::InvokeHandler linkTimed = [&timed] () {
        EXPECT_EQ (timed.asyncWrite (nullptr, "hello", 5, std::chrono::steady_clock::now () + 10s, true, true), -1);
        EXPECT_EQ (join::lastError, Errc::InvalidParam);
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&linkTimed), 0) << join::lastError.message ();

    timed.close ();
}

/**
 * @brief Test asyncWriteExactly method.
 */
TEST_F (UnixAsyncStreamSocket, asyncWriteExactly)
{
    std::vector<char> data (1 << 20, 'x');
    std::vector<char> sink (data.size ());
    UnixStream::AsyncSocket client;
    UnixStream::Acceptor acceptor;

    ASSERT_EQ (client.asyncWriteExactly (onWrite, "hello", 5), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (acceptor.create (_stallpath), 0) << join::lastError.message ();

    {
        UnixStream::Socket sock;

        if (sock.connect (_stallpath) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = UnixStream::AsyncSocket (std::move (sock));
    }

    UnixStream::Socket remote = acceptor.accept ();
    ASSERT_TRUE (remote.connected ()) << join::lastError.message ();

    ASSERT_NE (client.asyncWriteExactly (onWrite, data.data (), data.size ()), -1) << join::lastError.message ();
    ASSERT_EQ (remote.readExactly (sink.data (), sink.size (), _timeout), 0) << join::lastError.message ();
    ASSERT_EQ (sink, data);

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, data.size ());
    }

    ASSERT_NE (client.asyncWriteExactly (onWrite, data.data (), data.size (), 50ms), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_EQ (_code, std::errc::timed_out);
        ASSERT_LT (_transferred, data.size ());
    }

    for (size_t i = 0; i < UnixStream::AsyncSocket::_opCount; ++i)
    {
        ASSERT_NE (client.asyncWriteExactly (nullptr, data.data (), data.size ()), -1) << join::lastError.message ();
    }

    ASSERT_EQ (client.asyncWriteExactly (nullptr, data.data (), data.size ()), -1);
    ASSERT_EQ (join::lastError, Errc::OutOfMemory);

    remote.close ();
    client.close ();
}

/**
 * @brief Test remoteEndpoint method.
 */
TEST_F (UnixAsyncStreamSocket, remoteEndpoint)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.remoteEndpoint (), UnixStream::Endpoint{});

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
    }

    ASSERT_EQ (client.remoteEndpoint (), UnixStream::Endpoint (_serverpath));
    client.close ();
}

/**
 * @brief Test connected method.
 */
TEST_F (UnixAsyncStreamSocket, connected)
{
    UnixStream::AsyncSocket client;

    ASSERT_FALSE (client.connected ());

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
    }

    ASSERT_TRUE (client.connected ());
    client.close ();
    ASSERT_FALSE (client.connected ());
}

/**
 * @brief Test connecting method.
 */
TEST_F (UnixAsyncStreamSocket, connecting)
{
    UnixStream::AsyncSocket client;

    ASSERT_FALSE (client.connecting ());
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_FALSE (client.connecting ());
    client.close ();
}

/**
 * @brief Test mtu method.
 */
TEST_F (UnixAsyncStreamSocket, mtu)
{
    UnixStream::AsyncSocket client;

    ASSERT_EQ (client.mtu (), -1);
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.mtu (), -1);
    client.close ();
}

/**
 * @brief Test asyncRead method resubmitted from its own handler.
 */
TEST_F (UnixAsyncStreamSocket, resubmit)
{
    UnixStream::AsyncSocket client;

    _current = &client;
    _rearms = 1;

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_NE (client.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();
    ASSERT_NE (client.asyncWrite (nullptr, "one", 3), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, 3u);
    }

    ASSERT_NE (client.asyncWrite (nullptr, "two", 3), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (_transferred, 3u);
        ASSERT_EQ (std::string (_buf, 3), "two");
    }

    _rearms = 1;

    ASSERT_NE (client.asyncWrite (onWrite, "three", 5), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 5;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    client.close ();
    _current = nullptr;
}

/**
 * @brief Test close from within the write completion handler.
 */
TEST_F (UnixAsyncStreamSocket, closeFromWriteHandler)
{
    UnixStream::AsyncSocket client;

    _current = &client;

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _serverpath),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_NE (client.asyncWrite (
                   [] (const std::error_code& ec, [[maybe_unused]] size_t size) {
                       _current->close ();

                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   "hello", 5),
               -1)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_FALSE (client.opened ());
    _current = nullptr;
}

/**
 * @brief Test close from within the read completion handler.
 */
TEST_F (UnixAsyncStreamSocket, closeFromReadHandler)
{
    const std::vector<char> data (1 << 20);
    UnixStream::Acceptor acceptor;
    UnixStream::AsyncSocket client;

    _current = &client;

    ASSERT_EQ (acceptor.create (_stallpath), 0) << join::lastError.message ();
    ASSERT_EQ (client.asyncConnect (onConnect, _stallpath), 0) << join::lastError.message ();

    UnixStream::Socket server = acceptor.accept ();
    ASSERT_TRUE (server.connected ()) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (client.setOption (UnixStream::Socket::SndBuffer, 65536), 0) << join::lastError.message ();
    ASSERT_NE (client.asyncRead (
                   [] (const std::error_code& ec, const char*, size_t, bool) {
                       _current->close ();

                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   _buf, sizeof (_buf)),
               -1)
        << join::lastError.message ();
    ASSERT_NE (client.asyncWrite (nullptr, data.data (), data.size ()), -1) << join::lastError.message ();
    ASSERT_NE (client.asyncWrite (nullptr, data.data (), data.size ()), -1) << join::lastError.message ();

    server.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_TRUE (_code);
    }

    ASSERT_FALSE (client.opened ());
    client.close ();

    Proactor proactor;
    Thread th ([&proactor] () {
        proactor.run ();
    });
    UnixStream::AsyncSocket stopped (proactor);

    _current = &stopped;

    ASSERT_EQ (stopped.asyncConnect (onConnect, _serverpath), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    for (int i = 0; i < 3; ++i)
    {
        ASSERT_NE (stopped.asyncRead (
                       [] (const std::error_code&, const char*, size_t, bool) {
                           _current->close ();

                           ScopedLock<Mutex> lock (_mut);
                           ++_completions;
                           _cond.signal ();
                       },
                       _buf, sizeof (_buf)),
                   -1)
            << join::lastError.message ();
    }

    proactor.stop ();
    th.join ();

    ASSERT_EQ (_completions, 6);
    ASSERT_FALSE (stopped.opened ());
    _current = nullptr;
}

/**
 * @brief Test a peer closing its side of the connection.
 */
TEST_F (UnixAsyncStreamSocket, halfClose)
{
    const std::vector<char> data (1 << 20);
    std::vector<char> sink (1 << 16);
    size_t smallest = data.size ();
    UnixStream::Acceptor acceptor;
    UnixStream::AsyncSocket client;

    ASSERT_EQ (acceptor.create (_stallpath), 0) << join::lastError.message ();
    ASSERT_EQ (client.asyncConnect (onConnect, _stallpath), 0) << join::lastError.message ();

    UnixStream::Socket server = acceptor.accept ();
    ASSERT_TRUE (server.connected ()) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (client.setOption (UnixStream::Socket::SndBuffer, 65536), 0) << join::lastError.message ();
    ASSERT_EQ (server.writeExactly ("hello", 5), 0) << join::lastError.message ();
    ASSERT_EQ (::shutdown (server.handle (), SHUT_WR), 0);

    for (int i = 0; i < 2; ++i)
    {
        ASSERT_NE (client.asyncWrite (
                       [&smallest] (const std::error_code& ec, size_t size) {
                           ScopedLock<Mutex> lock (_mut);
                           _code = ec;
                           smallest = std::min (smallest, size);
                           ++_completions;
                           _cond.signal ();
                       },
                       data.data (), data.size ()),
                   -1)
            << join::lastError.message ();
    }

    ASSERT_NE (client.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();

    while (server.waitReadyRead (std::chrono::milliseconds (100)))
    {
        ASSERT_GT (server.read (sink.data (), sink.size ()), 0) << join::lastError.message ();
    }

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 4;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_GT (smallest, 0u);
        ASSERT_EQ (_transferred, 5u);
        ASSERT_EQ (std::string (_buf, 5), "hello");
    }

    ASSERT_NE (client.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 5;
        }));
        ASSERT_EQ (_code, Errc::ConnectionClosed) << _code.message ();
    }

    client.close ();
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
