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
#include <join/async_socket.hpp>
#include <join/condition.hpp>
#ifdef JOIN_HAS_IO_URING
#include <join/io_policy.hpp>
#endif
#include <join/proactor.hpp>
#include <join/thread.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <algorithm>
#include <chrono>
#include <limits>
#include <vector>

// C.
#include <sys/socket.h>
#include <unistd.h>
#include <cstdint>
#include <cstring>

using namespace std::chrono_literals;

using join::Errc;
using join::Mutex;
using join::Condition;
using join::ScopedLock;
using join::IpAddress;
using join::Thread;
using join::Tcp;
using join::LocalMem;
using join::Proactor;
using join::ProactorThread;

#ifdef JOIN_HAS_IO_URING
/**
 * @brief policy declaring fixed buffers.
 */
struct FixedPolicy : join::IoDefaultPolicy
{
    static constexpr uint32_t fixedBufferCount = 4;
    static constexpr uint32_t fixedBufferSize = 4096;
};

using FixedProactorThread = join::BasicProactorThread<FixedPolicy>;
using FixedAsyncSocket = join::BasicAsyncStreamSocket<Tcp, join::BasicProactor<FixedPolicy>>;
#endif

/**
 * @brief Class used to test the unix asynchronous stream socket API.
 */
class TcpAsyncSocket : public ::testing::Test
{
protected:
    /**
     * @brief Sets up the test fixture.
     */
    void SetUp () override
    {
        ASSERT_EQ (_server.create ({IpAddress::ipv6Wildcard, _port}), 0) << join::lastError.message ();
        ASSERT_EQ (_server.asyncAccept (onEchoAccept), 0) << join::lastError.message ();

        ScopedLock<Mutex> lock (_mut);

        _code = {};
        _completions = 0;
        _more = false;
        _transferred = 0;
        _rearms = 0;
    }

    /**
     * @brief Tears down the test fixture.
     */
    void TearDown () override
    {
        peer ().close ();
        _server.close ();
    }

    /**
     * @brief get the socket accepted by the echo server.
     * @return the socket accepted by the echo server.
     */
    static Tcp::AsyncSocket& peer ()
    {
        static Tcp::AsyncSocket sock;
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
    static void onEchoAccept (Tcp::Socket&& sock, const std::error_code& ec, [[maybe_unused]] bool more)
    {
        if (!ec)
        {
            peer () = Tcp::AsyncSocket (std::move (sock));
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
            _current->asyncConnect (onConnect, {_host, _port});
        }

        ScopedLock<Mutex> lock (_mut);

        _code = ec;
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
    Tcp::AsyncAcceptor _server;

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
    static Tcp::AsyncSocket* _current;

    /// number of resubmissions left to perform from the read handler.
    static int _rearms;

    /// host.
    static const IpAddress _host;

    /// unreachable host keeping a connection attempt pending.
    static const IpAddress _blackhole;

    /// port.
    static const uint16_t _port;
    static const uint16_t _stallport;

    /// timeout.
    static const std::chrono::milliseconds _timeout;
};

Mutex TcpAsyncSocket::_mut;
Condition TcpAsyncSocket::_cond;
std::error_code TcpAsyncSocket::_code;
int TcpAsyncSocket::_completions = 0;
size_t TcpAsyncSocket::_transferred = 0;
char TcpAsyncSocket::_buf[1024] = {};
bool TcpAsyncSocket::_more = false;
char TcpAsyncSocket::_echobuf[1024] = {};
Tcp::AsyncSocket* TcpAsyncSocket::_current = nullptr;
int TcpAsyncSocket::_rearms = 0;
const IpAddress TcpAsyncSocket::_host = "::1";
const IpAddress TcpAsyncSocket::_blackhole = "192.0.2.1";
const uint16_t TcpAsyncSocket::_port = 5034;
const uint16_t TcpAsyncSocket::_stallport = 5035;
const std::chrono::milliseconds TcpAsyncSocket::_timeout{1000};

/**
 * @brief Test move.
 */
TEST_F (TcpAsyncSocket, move)
{
    Tcp::AsyncSocket client1, client3;

    ASSERT_EQ (client1.asyncConnect (onConnect, {_host, _port}), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    Tcp::AsyncSocket client2 (std::move (client1));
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

    Tcp::AsyncSocket pending;

    ASSERT_EQ (pending.asyncConnect (onConnect, {_blackhole, _port}), 0) << join::lastError.message ();
    ASSERT_TRUE (pending.connecting ());

    Tcp::AsyncSocket moved (std::move (pending));

    ASSERT_TRUE (moved.connecting ());
    ASSERT_FALSE (pending.opened ());
    ASSERT_EQ (moved.cancelConnect (), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_EQ (_code, std::errc::operation_canceled);
    }

    moved.close ();

    Tcp::Acceptor timedAcceptor;
    Tcp::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create ({_host, _stallport}), 0) << join::lastError.message ();
    if (timedSock.connect ({_host, _stallport}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    Tcp::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    Tcp::AsyncSocket timed (std::move (timedSock));

    ASSERT_NE (timed.asyncRead (onRead, _buf, sizeof (_buf), 50ms), -1) << join::lastError.message ();

    Tcp::AsyncSocket target (std::move (timed));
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
 * @brief Test create method.
 */
TEST_F (TcpAsyncSocket, create)
{
    Tcp::AsyncAllocator allocator;

    {
        Tcp::AsyncSocket client (allocator);

        ASSERT_EQ (client.asyncConnect (onConnect, {_host, _port}), 0) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 1;
            }));
            ASSERT_FALSE (_code) << _code.message ();
        }

        ASSERT_NE (client.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();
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
    }

    ASSERT_EQ (_server.asyncAccept (onEchoAccept), 0) << join::lastError.message ();

    Tcp::Socket sock;

    if (sock.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

    {
        Tcp::AsyncSocket client (std::move (sock), allocator);

        ASSERT_NE (client.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();
        ASSERT_NE (client.asyncWrite (nullptr, "hello", 5), -1) << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 3;
            }));
            ASSERT_FALSE (_code) << _code.message ();
            ASSERT_EQ (_transferred, 5u);
            ASSERT_EQ (std::string (_buf, 5), "hello");
        }
    }

    ASSERT_TRUE (allocator.reserveAll ());
    allocator.releaseAll ();
}

/**
 * @brief Test destruction without closing the socket.
 */
TEST_F (TcpAsyncSocket, destroy)
{
    Tcp::Acceptor acceptor;

    ASSERT_EQ (acceptor.create ({_host, _stallport}), 0) << join::lastError.message ();

    for (int i = 0; i < 100; ++i)
    {
        Tcp::Socket sock;

        if (sock.connect ({_host, _stallport}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        Tcp::AsyncSocket client (std::move (sock));

        ASSERT_NE (client.asyncWait (nullptr, false, true), -1) << join::lastError.message ();
    }
}

/**
 * @brief Test open method.
 */
TEST_F (TcpAsyncSocket, open)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.open (), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);
    client.close ();
}

/**
 * @brief Test close method.
 */
TEST_F (TcpAsyncSocket, close)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_TRUE (client.opened ());
    client.close ();
    ASSERT_FALSE (client.opened ());

    for (int i = 0; i < 10; ++i)
    {
        Tcp::AsyncSocket closing;

        ASSERT_EQ (closing.asyncConnect (nullptr, {_blackhole, _port}), 0) << join::lastError.message ();
        ASSERT_TRUE (closing.connecting ());

        closing.close ();
        ASSERT_FALSE (closing.opened ());
    }
}

/**
 * @brief Test asyncWait method.
 */
TEST_F (TcpAsyncSocket, asyncWait)
{
    Tcp::AsyncSocket client;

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
                   {_host, _port}),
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

    for (size_t i = 0; i < Tcp::AsyncSocket::_opCount; ++i)
    {
        ASSERT_NE (client.asyncWait (nullptr, true, false), -1) << join::lastError.message ();
    }

    ASSERT_EQ (client.asyncWait (nullptr, true, false), -1);
    ASSERT_EQ (join::lastError, Errc::OutOfMemory);

    for (size_t i = 0; i < Tcp::AsyncSocket::_slotCount; ++i)
    {
        ASSERT_EQ (client.cancel (i), 0) << join::lastError.message ();
    }

    ASSERT_NE (client.asyncWait (onReportWait, true, false), -1) << join::lastError.message ();

    linger sl{.l_onoff = 1, .l_linger = 0};
    ASSERT_EQ (setsockopt (peer ().handle (), SOL_SOCKET, SO_LINGER, &sl, sizeof (sl)), 0) << strerror (errno);
    peer ().close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::connection_reset;
        }));
        ASSERT_FALSE (_more);
    }

    client.close ();

    Tcp::Acceptor timedAcceptor;
    Tcp::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create ({_host, _stallport}), 0) << join::lastError.message ();
    if (timedSock.connect ({_host, _stallport}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    Tcp::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    Tcp::AsyncSocket timed (std::move (timedSock));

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
TEST_F (TcpAsyncSocket, asyncWaitMulti)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.asyncWaitMulti (nullptr, true, false), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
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

    _current = new Tcp::AsyncSocket (std::move (client));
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
TEST_F (TcpAsyncSocket, cancel)
{
    {
        Tcp::AsyncSocket client;

        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();
        ASSERT_EQ (client.cancel (Tcp::AsyncSocket::_slotCount), -1);
        ASSERT_EQ (join::lastError, Errc::InvalidParam);

        ASSERT_EQ (client.asyncConnect (
                       [] (const std::error_code& ec) {
                           ScopedLock<Mutex> lock (_mut);
                           _code = ec;
                           ++_completions;
                           _cond.signal ();
                       },
                       {_host, _port}),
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
        Tcp::AsyncSocket client;

        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();
        ASSERT_EQ (client.cancel (Tcp::AsyncSocket::_slotCount), -1);
        ASSERT_EQ (join::lastError, Errc::InvalidParam);

        ASSERT_EQ (client.asyncConnect (
                       [] (const std::error_code& ec) {
                           ScopedLock<Mutex> lock (_mut);
                           _code = ec;
                           ++_completions;
                           _cond.signal ();
                       },
                       {_host, _port}),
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

        for (size_t i = 1; i < Tcp::AsyncSocket::_opCount; ++i)
        {
            ASSERT_NE (client.asyncRead (nullptr, _buf, sizeof (_buf)), -1) << join::lastError.message ();
        }

        ASSERT_EQ (client.asyncRead (nullptr, _buf, sizeof (_buf)), -1);
        ASSERT_EQ (join::lastError, Errc::OutOfMemory);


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
        Tcp::AsyncSocket client;

        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();
        ASSERT_EQ (client.cancel (Tcp::AsyncSocket::_slotCount), -1);
        ASSERT_EQ (join::lastError, Errc::InvalidParam);
        ASSERT_EQ (client.open (), 0) << join::lastError.message ();
        ASSERT_EQ (client.cancel (0), 0) << join::lastError.message ();
        client.close ();

        Tcp::Acceptor stall;
        Tcp::AsyncSocket sender;

        ASSERT_EQ (stall.create ({IpAddress::ipv6Wildcard, _stallport}), 0) << join::lastError.message ();

        ASSERT_EQ (sender.asyncConnect (
                       [] (const std::error_code& ec) {
                           ScopedLock<Mutex> lock (_mut);
                           _code = ec;
                           ++_completions;
                           _cond.signal ();
                       },
                       {_host, _stallport}),
                   0)
            << join::lastError.message ();

        {
            ScopedLock<Mutex> lock (_mut);
            ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
                return _completions >= 1;
            }));
            ASSERT_FALSE (_code) << _code.message ();
        }

        Tcp::Socket peer = stall.accept ();
        ASSERT_TRUE (peer.connected ());

        ASSERT_EQ (sender.setOption (Tcp::Socket::SndBuffer, 4096), 0) << join::lastError.message ();
        ASSERT_EQ (peer.setOption (Tcp::Socket::RcvBuffer, 4096), 0) << join::lastError.message ();

        int filled = 0;
        while ((filled < 4096) && (::write (sender.handle (), _buf, sizeof (_buf)) != -1))
        {
            ++filled;
        }

        ASSERT_LT (filled, 4096);

        ssize_t index = sender.asyncWrite (onWrite, _buf, sizeof (_buf));
        ASSERT_NE (index, -1) << join::lastError.message ();

        for (size_t i = 1; i < Tcp::AsyncSocket::_opCount; ++i)
        {
            ASSERT_NE (sender.asyncWrite (nullptr, _buf, sizeof (_buf)), -1) << join::lastError.message ();
        }

        ASSERT_EQ (sender.asyncWrite (nullptr, _buf, sizeof (_buf)), -1);
        ASSERT_EQ (join::lastError, Errc::OutOfMemory);


        ASSERT_EQ (sender.asyncConnect (nullptr, {_host, _stallport}), -1);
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

#ifdef JOIN_HAS_IO_URING
/**
 * @brief Test flush method.
 */
TEST_F (TcpAsyncSocket, flush)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();

    ASSERT_NE (client.asyncWait (onReportWait, true, false, false), -1) << join::lastError.message ();
    ASSERT_EQ (client.flush (), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_EQ (_code, Errc::ConnectionClosed);
    }

    client.close ();
}

#endif

/**
 * @brief Test localEndpoint method.
 */
TEST_F (TcpAsyncSocket, localEndpoint)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.localEndpoint (), Tcp::Endpoint{});
    ASSERT_EQ (client.open (Tcp::v6 ()), 0) << join::lastError.message ();
    ASSERT_EQ (client.bind (IpAddress (AF_INET6)), 0) << join::lastError.message ();
    ASSERT_EQ (client.localEndpoint ().ip (), IpAddress (AF_INET6));
    client.close ();
}

/**
 * @brief Test opened method.
 */
TEST_F (TcpAsyncSocket, opened)
{
    Tcp::AsyncSocket client;

    ASSERT_FALSE (client.opened ());
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_TRUE (client.opened ());
    client.close ();
    ASSERT_FALSE (client.opened ());
}

/**
 * @brief Test family method.
 */
TEST_F (TcpAsyncSocket, family)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.open (Tcp::v6 ()), 0) << join::lastError.message ();
    ASSERT_EQ (client.family (), AF_INET6);
    client.close ();
}

/**
 * @brief Test type method.
 */
TEST_F (TcpAsyncSocket, type)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.type (), SOCK_STREAM);
    client.close ();
}

/**
 * @brief Test protocol method.
 */
TEST_F (TcpAsyncSocket, protocol)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.protocol (), IPPROTO_TCP);
    client.close ();
}

/**
 * @brief Test handle method.
 */
TEST_F (TcpAsyncSocket, handle)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.handle (), -1);
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_GT (client.handle (), -1);
    client.close ();
    ASSERT_EQ (client.handle (), -1);
}

/**
 * @brief Test bind method.
 */
TEST_F (TcpAsyncSocket, bind)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.open (Tcp::v6 ()), 0) << join::lastError.message ();
    ASSERT_EQ (client.bind (IpAddress (AF_INET6)), 0) << join::lastError.message ();
    client.close ();
}

/**
 * @brief Test bindToDevice method.
 */
TEST_F (TcpAsyncSocket, bindToDevice)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.bindToDevice ("lo"), -1);
    ASSERT_EQ (client.open (Tcp::v6 ()), 0) << join::lastError.message ();
    ASSERT_EQ (client.bindToDevice ("lo"), 0) << join::lastError.message ();
    ASSERT_EQ (client.bindToDevice ("foo"), -1);
    client.close ();
}

/**
 * @brief Test canRead method.
 */
TEST_F (TcpAsyncSocket, canRead)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.canRead (), -1);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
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
TEST_F (TcpAsyncSocket, cancelConnect)
{
    Tcp::AsyncSocket client;

    Proactor idle;
    Tcp::AsyncSocket parked (idle);
    ASSERT_EQ (parked.cancelConnect (), 0) << join::lastError.message ();

    ASSERT_EQ (client.cancelConnect (), 0) << join::lastError.message ();
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.cancelConnect (), 0) << join::lastError.message ();
    client.close ();

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_blackhole, _port}),
               0)
        << join::lastError.message ();

    ASSERT_TRUE (client.connecting ());

    ASSERT_EQ (client.asyncConnect (nullptr, {_blackhole, _port}), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);

    ASSERT_EQ (client.cancelConnect (), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_EQ (_code, std::errc::operation_canceled);
    }

    client.close ();

    Tcp::AsyncSocket closing;

    ASSERT_EQ (closing.asyncConnect (onConnect, {_blackhole, _port}), 0) << join::lastError.message ();
    ASSERT_TRUE (closing.connecting ());

    closing.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_EQ (_code, std::errc::operation_canceled);
    }

    Tcp::AsyncSocket reading;

    ASSERT_EQ (reading.asyncConnect (nullptr, {_blackhole, _port}), 0) << join::lastError.message ();
    ASSERT_NE (reading.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();
    ASSERT_EQ (reading.cancelConnect (), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_EQ (_code, std::errc::operation_canceled);
    }

    reading.close ();
}

/**
 * @brief Test asyncReadMulti method.
 */
TEST_F (TcpAsyncSocket, asyncReadMulti)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.asyncReadMulti (nullptr, 0), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
               0)
        << join::lastError.message ();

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

    for (size_t i = 0; i < Tcp::AsyncSocket::_opCount; ++i)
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
TEST_F (TcpAsyncSocket, setOption)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.setOption (Tcp::Socket::RcvBuffer, 1500), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_EQ (client.setOption (Tcp::Socket::NoDelay, 1), 0) << join::lastError.message ();
    client.close ();
}

/**
 * @brief Test asyncConnect method.
 */
TEST_F (TcpAsyncSocket, asyncConnect)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   Tcp::Endpoint (_host, 1)),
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
                   {_host, _port}),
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
    ASSERT_EQ (client.remoteEndpoint (), Tcp::Endpoint (_host, _port));
    client.close ();

    Tcp::AsyncSocket retry;

    _current = &retry;
    _rearms = 1;

    ASSERT_EQ (retry.asyncConnect (onConnect, Tcp::Endpoint (_host, 1)), 0) << join::lastError.message ();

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

    Tcp::AsyncSocket refused;

    Proactor::InvokeHandler connectRead = [&refused] () {
        EXPECT_EQ (refused.asyncConnect (onConnect, Tcp::Endpoint (_host, 1)), 0) << join::lastError.message ();
        EXPECT_NE (refused.asyncRead (nullptr, _buf, sizeof (_buf)), -1) << join::lastError.message ();
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&connectRead), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 5;
        }));
        ASSERT_EQ (_code, std::errc::connection_refused);
    }

    ASSERT_FALSE (refused.opened ());

    Proactor::InvokeHandler connectWait = [&refused] () {
        EXPECT_EQ (refused.asyncConnect (onConnect, Tcp::Endpoint (_host, 1)), 0) << join::lastError.message ();
        EXPECT_NE (refused.asyncWait (nullptr, true, false), -1) << join::lastError.message ();
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&connectWait), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 6;
        }));
        ASSERT_EQ (_code, std::errc::connection_refused);
    }

    ASSERT_FALSE (refused.opened ());

    Proactor::InvokeHandler waitConnect = [&refused] () {
        EXPECT_EQ (refused.open (Tcp::v6 ()), 0) << join::lastError.message ();
        EXPECT_NE (refused.asyncWait (nullptr, false, true), -1) << join::lastError.message ();
        EXPECT_EQ (refused.asyncConnect (onConnect, Tcp::Endpoint (_host, 1)), 0) << join::lastError.message ();
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&waitConnect), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 7;
        }));
        ASSERT_EQ (_code, std::errc::connection_refused);
    }

    ASSERT_FALSE (refused.opened ());
    refused.close ();

    Tcp::AsyncSocket timed;

    ASSERT_EQ (timed.asyncConnect (onConnect, {_blackhole, _port}, 50ms), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
        _code = {};
    }

    ASSERT_FALSE (timed.connecting ());
    ASSERT_FALSE (timed.opened ());

    ASSERT_EQ (timed.asyncConnect (onConnect, {_blackhole, _port}, std::chrono::steady_clock::now () - 1s), 0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _code == std::errc::timed_out;
        }));
        _code = {};
    }

    std::error_code readCode;

    Proactor::InvokeHandler timedRead = [&timed, &readCode] () {
        EXPECT_EQ (timed.asyncConnect (onConnect, {_blackhole, _port}, 50ms), 0) << join::lastError.message ();
        EXPECT_NE (timed.asyncRead (
                       [&readCode] (const std::error_code& ec, [[maybe_unused]] const char* data,
                                    [[maybe_unused]] size_t size, [[maybe_unused]] bool more) {
                           ScopedLock<Mutex> lock (_mut);
                           readCode = ec;
                           _cond.signal ();
                       },
                       _buf, sizeof (_buf)),
                   -1)
            << join::lastError.message ();
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&timedRead), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&readCode] () {
            return (_code == std::errc::timed_out) && (readCode == std::errc::operation_canceled);
        }));
        _completions = 0;
    }

    _current = &timed;
    _rearms = 1;

    ASSERT_EQ (timed.asyncConnect (onConnect, {_blackhole, _port}, 50ms), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_TRUE (timed.connected ());
    timed.close ();
    _current = nullptr;

    ASSERT_EQ (timed.asyncConnect (onConnect, {_host, _port}, 10s), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_TRUE (timed.connected ());
    timed.close ();
}

/**
 * @brief Test asyncDisconnect method.
 */
TEST_F (TcpAsyncSocket, asyncDisconnect)
{
    Tcp::AsyncSocket client;
    Tcp::Acceptor acceptor;
    char tmp[16] = {};

    ASSERT_EQ (client.asyncDisconnect (onConnect), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (acceptor.create ({_host, _stallport}), 0) << join::lastError.message ();

    {
        Tcp::Socket sock;

        if (sock.connect ({_host, _stallport}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = Tcp::AsyncSocket (std::move (sock));
    }

    Tcp::Socket remote = acceptor.accept ();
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
        Tcp::Socket sock;

        if (sock.connect ({_host, _stallport}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = Tcp::AsyncSocket (std::move (sock));
    }

    Tcp::Socket remote2 = acceptor.accept ();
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

    {
        Tcp::Socket sock;

        if (sock.connect ({_host, _stallport}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = Tcp::AsyncSocket (std::move (sock));
    }

    Tcp::Socket remote3 = acceptor.accept ();
    ASSERT_TRUE (remote3.connected ()) << join::lastError.message ();

    ASSERT_EQ (client.asyncDisconnect (onConnect, 10s), 0) << join::lastError.message ();

    linger sl{.l_onoff = 1, .l_linger = 0};
    ASSERT_EQ (setsockopt (remote3.handle (), SOL_SOCKET, SO_LINGER, &sl, sizeof (sl)), 0) << strerror (errno);
    remote3.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 6;
        }));
        ASSERT_EQ (_code, std::errc::connection_reset);
    }

    ASSERT_EQ (client.asyncDisconnect (onConnect), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    client.close ();
}

/**
 * @brief Test asyncRead method.
 */
TEST_F (TcpAsyncSocket, asyncRead)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.asyncRead (nullptr, _buf, sizeof (_buf)), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (client.asyncRead (nullptr, _buf, static_cast<size_t> (std::numeric_limits<uint32_t>::max ()) + 1), -1);
    ASSERT_EQ (join::lastError, std::errc::message_size);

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

    peer ().close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 3;
        }));
        ASSERT_EQ (_code, Errc::ConnectionClosed) << _code.message ();
        ASSERT_EQ (_transferred, 0u);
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
            return _completions >= 4;
        }));
        ASSERT_EQ (_code, std::errc::bad_file_descriptor) << _code.message ();
    }

    client.close ();

    Tcp::Acceptor timedAcceptor;
    Tcp::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create ({_host, _stallport}), 0) << join::lastError.message ();
    if (timedSock.connect ({_host, _stallport}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    Tcp::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    Tcp::AsyncSocket timed (std::move (timedSock));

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
TEST_F (TcpAsyncSocket, asyncReadExactly)
{
    Tcp::AsyncSocket client;
    Tcp::Acceptor acceptor;

    ASSERT_EQ (client.asyncReadExactly (onRead, _buf, 10), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (acceptor.create ({_host, _stallport}), 0) << join::lastError.message ();

    {
        Tcp::Socket sock;

        if (sock.connect ({_host, _stallport}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = Tcp::AsyncSocket (std::move (sock));
    }

    Tcp::Socket remote = acceptor.accept ();
    ASSERT_TRUE (remote.connected ()) << join::lastError.message ();

    ASSERT_EQ (client.asyncReadExactly (nullptr, _buf, static_cast<size_t> (std::numeric_limits<uint32_t>::max ()) + 1),
               -1);
    ASSERT_EQ (join::lastError, std::errc::message_size);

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
        Tcp::Socket sock;

        if (sock.connect ({_host, _stallport}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = Tcp::AsyncSocket (std::move (sock));
    }

    Tcp::Socket remote2 = acceptor.accept ();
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

    for (size_t i = 0; i < Tcp::AsyncSocket::_opCount; ++i)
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
TEST_F (TcpAsyncSocket, asyncWrite)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.asyncWrite (nullptr, "hello", 5), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (client.asyncWrite (nullptr, "hello", static_cast<size_t> (std::numeric_limits<uint32_t>::max ()) + 1),
               -1);
    ASSERT_EQ (join::lastError, std::errc::message_size);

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

#ifdef JOIN_HAS_IO_URING
    FixedAsyncSocket fixed (FixedProactorThread::proactor ());
    int base = 0;

    {
        ScopedLock<Mutex> lock (_mut);
        base = _completions;
    }

    ASSERT_EQ (_server.asyncAccept (onEchoAccept), 0) << join::lastError.message ();
    ASSERT_EQ (fixed.asyncConnect (onConnect, {_host, _port}), 0) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [base] () {
            return _completions > base;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        base = _completions;
    }

    char* arena = FixedProactorThread::proactor ().fixedBuffer ().acquire (4096);
    ASSERT_NE (arena, nullptr) << join::lastError.message ();
    ::memcpy (arena, "arena", 5);

    ASSERT_NE (fixed.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();
    ASSERT_NE (fixed.asyncWrite (nullptr, arena, 5), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [base] () {
            return _completions > base;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (std::string (_buf, _transferred), "arena");
        base = _completions;
    }

    ASSERT_NE (fixed.asyncRead (onRead, _buf, sizeof (_buf)), -1) << join::lastError.message ();
    ASSERT_NE (fixed.asyncWrite (nullptr, "plain", 5), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [base] () {
            return _completions > base;
        }));
        ASSERT_FALSE (_code) << _code.message ();
        ASSERT_EQ (std::string (_buf, _transferred), "plain");
    }

    fixed.close ();

    FixedProactorThread::proactor ().fixedBuffer ().release (arena);
#endif

    Tcp::Acceptor timedAcceptor;
    Tcp::Socket timedSock;

    ASSERT_EQ (timedAcceptor.create ({_host, _stallport}), 0) << join::lastError.message ();
    if (timedSock.connect ({_host, _stallport}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (timedSock.waitConnected (_timeout)) << join::lastError.message ();

    Tcp::Socket timedPeer = timedAcceptor.accept ();
    ASSERT_TRUE (timedPeer.connected ()) << join::lastError.message ();

    Tcp::AsyncSocket timed (std::move (timedSock));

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
TEST_F (TcpAsyncSocket, asyncWriteExactly)
{
    std::vector<char> data (1 << 20, 'x');
    std::vector<char> sink (data.size ());
    Tcp::AsyncSocket client;
    Tcp::Acceptor acceptor;

    ASSERT_EQ (client.asyncWriteExactly (onWrite, "hello", 5), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (acceptor.create ({_host, _stallport}), 0) << join::lastError.message ();

    {
        Tcp::Socket sock;

        if (sock.connect ({_host, _stallport}) == -1)
        {
            ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
        }
        ASSERT_TRUE (sock.waitConnected (_timeout)) << join::lastError.message ();

        client = Tcp::AsyncSocket (std::move (sock));
    }

    Tcp::Socket remote = acceptor.accept ();
    ASSERT_TRUE (remote.connected ()) << join::lastError.message ();

    ASSERT_EQ (
        client.asyncWriteExactly (nullptr, "hello", static_cast<size_t> (std::numeric_limits<uint32_t>::max ()) + 1),
        -1);
    ASSERT_EQ (join::lastError, std::errc::message_size);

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

    data.resize (32 << 20, 'x');

    ASSERT_NE (client.asyncWriteExactly (onWrite, data.data (), data.size (), 50ms), -1) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_EQ (_code, std::errc::timed_out);
        ASSERT_LT (_transferred, data.size ());
    }

    for (size_t i = 0; i < Tcp::AsyncSocket::_opCount; ++i)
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
TEST_F (TcpAsyncSocket, remoteEndpoint)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.remoteEndpoint (), Tcp::Endpoint{});

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
    }

    ASSERT_EQ (client.remoteEndpoint (), Tcp::Endpoint (_host, _port));
    client.close ();
}

/**
 * @brief Test connected method.
 */
TEST_F (TcpAsyncSocket, connected)
{
    Tcp::AsyncSocket client;

    ASSERT_FALSE (client.connected ());

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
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
TEST_F (TcpAsyncSocket, connecting)
{
    Tcp::AsyncSocket client;

    ASSERT_FALSE (client.connecting ());
    ASSERT_EQ (client.open (), 0) << join::lastError.message ();
    ASSERT_FALSE (client.connecting ());
    client.close ();
}

/**
 * @brief Test mtu method.
 */
TEST_F (TcpAsyncSocket, mtu)
{
    Tcp::AsyncSocket client;

    ASSERT_EQ (client.mtu (), -1);

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
               0)
        << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
    }

    ASSERT_NE (client.mtu (), -1) << join::lastError.message ();
    client.close ();
    ASSERT_EQ (client.mtu (), -1);
}

/**
 * @brief Test asyncRead method resubmitted from its own handler.
 */
TEST_F (TcpAsyncSocket, resubmit)
{
    Tcp::AsyncSocket client;

    _current = &client;
    _rearms = 1;

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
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
TEST_F (TcpAsyncSocket, closeFromWriteHandler)
{
    Tcp::AsyncSocket client;

    _current = &client;

    ASSERT_EQ (client.asyncConnect (
                   [] (const std::error_code& ec) {
                       ScopedLock<Mutex> lock (_mut);
                       _code = ec;
                       ++_completions;
                       _cond.signal ();
                   },
                   {_host, _port}),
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
TEST_F (TcpAsyncSocket, closeFromReadHandler)
{
    const std::vector<char> data (1 << 20);
    Tcp::Acceptor acceptor;
    Tcp::AsyncSocket client;

    _current = &client;

    ASSERT_EQ (acceptor.create ({_host, _stallport}), 0) << join::lastError.message ();
    ASSERT_EQ (client.asyncConnect (onConnect, {_host, _stallport}), 0) << join::lastError.message ();

    Tcp::Socket server = acceptor.accept ();
    ASSERT_TRUE (server.connected ()) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (client.setOption (Tcp::Socket::SndBuffer, 65536), 0) << join::lastError.message ();
    ASSERT_NE (client.asyncRead (
                   [] (const std::error_code& ec, const char*, size_t, bool) {
                       _current->close ();
                       _current->asyncConnect (nullptr, {_blackhole, _port});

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

    const linger option{.l_onoff = 1, .l_linger = 0};
    ASSERT_EQ (::setsockopt (server.handle (), SOL_SOCKET, SO_LINGER, &option, sizeof (option)), 0);
    server.close ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 2;
        }));
        ASSERT_TRUE (_code);
    }

    Proactor::InvokeHandler barrier = [] () {
        return 0;
    };
    ASSERT_EQ (join::ProactorThread::proactor ().invoke (&barrier), 0) << join::lastError.message ();
    ASSERT_TRUE (client.connecting ());

    client.close ();

    Proactor proactor;
    Thread th ([&proactor] () {
        proactor.run ();
    });
    Tcp::AsyncSocket stopped (proactor);

    _current = &stopped;

    ASSERT_EQ (stopped.asyncConnect (onConnect, {_host, _port}), 0) << join::lastError.message ();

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
TEST_F (TcpAsyncSocket, halfClose)
{
    const std::vector<char> data (1 << 20);
    std::vector<char> sink (1 << 16);
    size_t smallest = data.size ();
    Tcp::Acceptor acceptor;
    Tcp::AsyncSocket client;

    ASSERT_EQ (acceptor.create ({_host, _stallport}), 0) << join::lastError.message ();
    ASSERT_EQ (client.asyncConnect (onConnect, {_host, _stallport}), 0) << join::lastError.message ();

    Tcp::Socket server = acceptor.accept ();
    ASSERT_TRUE (server.connected ()) << join::lastError.message ();

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [] () {
            return _completions >= 1;
        }));
        ASSERT_FALSE (_code) << _code.message ();
    }

    ASSERT_EQ (client.setOption (Tcp::Socket::SndBuffer, 65536), 0) << join::lastError.message ();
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
 * @brief Test has_zero_copy_v trait.
 */
TEST_F (TcpAsyncSocket, has_zero_copy_v)
{
    ASSERT_FALSE (join::has_zero_copy_v<join::Raw>);
#ifdef JOIN_HAS_XDP
    ASSERT_FALSE (join::has_zero_copy_v<join::Xdp>);
#endif
    ASSERT_FALSE (join::has_zero_copy_v<join::UnixDgram>);
    ASSERT_FALSE (join::has_zero_copy_v<join::UnixStream>);
    ASSERT_TRUE (join::has_zero_copy_v<join::Udp>);
    ASSERT_FALSE (join::has_zero_copy_v<join::Icmp>);
    ASSERT_TRUE (join::has_zero_copy_v<Tcp>);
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
