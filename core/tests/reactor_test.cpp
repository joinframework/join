/**
 * MIT License
 *
 * Copyright (c) 2022 Mathieu Rabine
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
#include <join/reactor.hpp>
#include <join/acceptor.hpp>
#include <join/condition.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <thread>
#include <chrono>
#include <atomic>

using namespace std::chrono_literals;

using join::Errc;
using join::Mutex;
using join::Condition;
using join::ScopedLock;
using join::Thread;
using join::Reactor;
using join::ReactorThread;
using join::Tcp;

/**
 * @brief Class used to test Reactor.
 */
class ReactorTest : public join::EventHandler, public ::testing::Test
{
protected:
    /**
     * @brief Sets up the test fixture.
     */
    void SetUp () override
    {
        ASSERT_EQ (_acceptor.create ({_host, _port}), 0) << join::lastError.message ();
    }

    /**
     * @brief Tears down the test fixture.
     */
    void TearDown () override
    {
        _server.close ();
        _client.close ();
        _acceptor.close ();
    }

    /**
     * @brief method called when data are ready to be read/accepted on handle.
     * @param fd file descriptor.
     */
    virtual void onReadable (int fd) override
    {
        {
            ScopedLock<Mutex> lock (_mut);
            _event.resize (_server.canRead ());
            _server.readExactly (&_event[0], _event.size ());
            EventHandler::onReadable (fd);
        }

        _cond.signal ();
    }

    /**
     * @brief method called when handle is ready to write.
     * @param fd file descriptor.
     */
    virtual void onWriteable (int fd) override
    {
        {
            ScopedLock<Mutex> lock (_mut);
            _event = "onWriteable";
            EventHandler::onWriteable (fd);
        }

        _cond.signal ();
    }

    /**
     * @brief method called when handle is closed.
     * @param fd file descriptor.
     */
    virtual void onClose (int fd) override
    {
        ReactorThread::reactor ().delHandler (this);
        ReactorThread::reactor ().addHandler (handle (), this);
        ReactorThread::reactor ().delHandler (this);
        _server.close ();

        {
            ScopedLock<Mutex> lock (_mut);
            _event = "onClose";
            EventHandler::onClose (fd);
        }

        _cond.signal ();
    }

    /**
     * @brief method called when an error occured on handle.
     * @param fd file descriptor.
     */
    virtual void onError (int fd) override
    {
        ReactorThread::reactor ().delHandler (this);
        ReactorThread::reactor ().addHandler (handle (), this);
        ReactorThread::reactor ().delHandler (this);
        _server.close ();

        {
            ScopedLock<Mutex> lock (_mut);
            _event = "onError";
            EventHandler::onError (fd);
        }

        _cond.signal ();
    }

    /**
     * @brief get native handle.
     * @return native handle.
     */
    virtual int handle () const noexcept
    {
        return _server.handle ();
    }

    /// server socket.
    static Tcp::Acceptor _acceptor;

    /// client socket.
    static Tcp::Socket _client;

    /// server socket.
    static Tcp::Socket _server;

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

    /// event.
    static std::string _event;
};

Tcp::Acceptor ReactorTest::_acceptor;
Tcp::Socket ReactorTest::_client (Tcp::Socket::NonBlocking);
Tcp::Socket ReactorTest::_server;
std::string ReactorTest::_host = "127.0.0.1";
uint16_t ReactorTest::_port = 5000;
const std::chrono::milliseconds ReactorTest::_timeout{1000};
Condition ReactorTest::_cond;
Mutex ReactorTest::_mut;
std::string ReactorTest::_event;

/**
 * @brief Test addHandler (write).
 */
TEST_F (ReactorTest, addWriteHandler)
{
    Reactor reactor;
    Thread th ([&reactor] () {
        reactor.run ();
    });

    // test invalid handler.
    ASSERT_EQ (reactor.addHandler (handle (), nullptr, EPOLLOUT), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    // test invalid handle.
    ASSERT_EQ (reactor.addHandler (handle (), this, EPOLLOUT), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    // test closed handle.
    int closed = ::socket (AF_UNIX, SOCK_STREAM, 0);
    ASSERT_NE (closed, -1) << strerror (errno);
    ASSERT_EQ (::close (closed), 0) << strerror (errno);
    ASSERT_EQ (reactor.addHandler (closed, this, EPOLLOUT), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    // connect sockets.
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    // test invalid event.
    ASSERT_EQ (reactor.addHandler (handle (), this, 0), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    // add write handler.
    ASSERT_EQ (reactor.addHandler (handle (), this, EPOLLOUT), 0) << join::lastError.message ();

    // test already in use.
    ASSERT_EQ (reactor.addHandler (handle (), this), 0) << join::lastError.message ();

    // delete handler.
    ASSERT_EQ (reactor.delHandler (this), 0) << join::lastError.message ();

    reactor.stop ();
    th.join ();
}

/**
 * @brief Test addHandler (read).
 */
TEST_F (ReactorTest, addReadHandler)
{
    Reactor reactor;
    Thread th ([&reactor] () {
        reactor.run ();
    });

    // test invalid handler.
    ASSERT_EQ (reactor.addHandler (handle (), nullptr), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    // test invalid handle.
    ASSERT_EQ (reactor.addHandler (handle (), this), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    // connect socket.
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    // test invalid event.
    ASSERT_EQ (reactor.addHandler (handle (), this, 0), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    // add read handler.
    ASSERT_EQ (reactor.addHandler (handle (), this), 0) << join::lastError.message ();

    // test already in use.
    ASSERT_EQ (reactor.addHandler (handle (), this, EPOLLOUT), 0) << join::lastError.message ();

    // test another handle.
    ASSERT_EQ (reactor.addHandler (_client.handle (), this), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);

    // delete handler
    ASSERT_EQ (reactor.delHandler (this), 0) << join::lastError.message ();

    reactor.stop ();
    th.join ();
}

/**
 * @brief Test delHandler.
 */
TEST_F (ReactorTest, delHandler)
{
    Reactor reactor;
    Thread th ([&reactor] () {
        reactor.run ();
    });

    // test invalid handle.
    ASSERT_EQ (reactor.delHandler (nullptr), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    // test unregistered handler.
    ASSERT_EQ (reactor.delHandler (this), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    // connect socket.
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    // add handler.
    ASSERT_EQ (reactor.addHandler (handle (), this), 0) << join::lastError.message ();

    // delete handler
    ASSERT_EQ (reactor.delHandler (this), 0) << join::lastError.message ();

    // test already deleted.
    ASSERT_EQ (reactor.delHandler (this), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    reactor.stop ();
    th.join ();
}

/**
 * @brief Test invoke.
 */
TEST_F (ReactorTest, invoke)
{
    Reactor reactor;
    Thread th ([&reactor] () {
        reactor.run ();
    });

    ASSERT_EQ (reactor.invoke (nullptr), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    Reactor::InvokeHandler empty;
    ASSERT_EQ (reactor.invoke (&empty), -1);
    ASSERT_EQ (join::lastError, Errc::InvalidParam);

    std::atomic<int> counter{0};

    Reactor::InvokeHandler nested = [&counter] () {
        ++counter;
        return 0;
    };
    Reactor::InvokeHandler fn = [&reactor, &nested, &counter] () {
        EXPECT_TRUE (reactor.isLoopThread ());
        EXPECT_EQ (reactor.invoke (&nested), 0);
        ++counter;
        return 0;
    };

    ASSERT_EQ (reactor.invoke (&fn), 0) << join::lastError.message ();
    ASSERT_EQ (counter.load (), 2);

    ASSERT_EQ (reactor.invoke (&nested, false), 0) << join::lastError.message ();
    ASSERT_EQ (reactor.invoke (&nested), 0) << join::lastError.message ();
    ASSERT_EQ (counter.load (), 4);

    reactor.stop ();
    th.join ();
}

#ifdef JOIN_HAS_NUMA
/**
 * @brief Test mbind.
 */
TEST_F (ReactorTest, mbind)
{
    Reactor reactor;

    ASSERT_EQ (reactor.mbind (0), 0) << join::lastError.message ();
}
#endif

/**
 * @brief Test mlock.
 */
TEST_F (ReactorTest, mlock)
{
    Reactor reactor;

    ASSERT_EQ (reactor.mlock (), 0) << join::lastError.message ();
}

/**
 * @brief Test isRunning.
 */
TEST_F (ReactorTest, isRunning)
{
    Reactor reactor;

    ASSERT_FALSE (reactor.isRunning ());

    Thread th ([&reactor] () {
        reactor.run ();
    });
    while (!reactor.isRunning ())
    {
    }

    ASSERT_TRUE (reactor.isRunning ());

    reactor.stop ();
    th.join ();

    ASSERT_FALSE (reactor.isRunning ());
}

/**
 * @brief Test waitStopped.
 */
TEST_F (ReactorTest, waitStopped)
{
    Reactor reactor;

    reactor.waitStopped ();

    Thread th ([&reactor] () {
        reactor.run ();
    });
    while (!reactor.isRunning ())
    {
    }

    reactor.stop (false);
    reactor.waitStopped ();

    ASSERT_FALSE (reactor.isRunning ());

    th.join ();

    Thread orphan;
    {
        Reactor dying;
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
 * @brief Test onReadable.
 */
TEST_F (ReactorTest, onReadable)
{
    // connect socket.
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    // tun thread
    ASSERT_EQ (ReactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::affinity (), 0);
    ASSERT_EQ (ReactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (ReactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (ReactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (ReactorThread::handle (), 0) << join::lastError.message ();

    // add read handler.
    ASSERT_EQ (ReactorThread::reactor ().addHandler (handle (), this), 0) << join::lastError.message ();

    // write random data.
    ASSERT_EQ (_client.writeExactly ("onReadable", strlen ("onReadable"), _timeout), 0) << join::lastError.message ();

    // wait for the onReadable notification.
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _event == "onReadable";
        }));
        _event.clear ();
    }

    // delete handler.
    ASSERT_EQ (ReactorThread::reactor ().delHandler (this), 0) << join::lastError.message ();
}

/**
 * @brief Test onWriteable.
 */
TEST_F (ReactorTest, onWriteable)
{
    // connect socket.
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    // tun thread
    ASSERT_EQ (ReactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::affinity (), 0);
    ASSERT_EQ (ReactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (ReactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (ReactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (ReactorThread::handle (), 0) << join::lastError.message ();

    // add write handler.
    ASSERT_EQ (ReactorThread::reactor ().addHandler (handle (), this, EPOLLOUT), 0) << join::lastError.message ();

    // wait for the onWriteable notification.
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _event == "onWriteable";
        }));
        _event.clear ();
    }

    /// delete handler.
    ASSERT_EQ (ReactorThread::reactor ().delHandler (this), 0) << join::lastError.message ();
}

/**
 * @brief Test onClose.
 */
TEST_F (ReactorTest, onClose)
{
    // connect socket.
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    // tun thread
    ASSERT_EQ (ReactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::affinity (), 0);
    ASSERT_EQ (ReactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (ReactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (ReactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (ReactorThread::handle (), 0) << join::lastError.message ();

    // add handler.
    ASSERT_EQ (ReactorThread::reactor ().addHandler (handle (), this), 0) << join::lastError.message ();

    // close immediately.
    _client.close ();

    // wait for the onClose notification.
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _event == "onClose";
        }));
        _event.clear ();
    }
}

/**
 * @brief Test onError.
 */
TEST_F (ReactorTest, onError)
{
    // connect socket.
    if (_client.connect ({_host, _port}) == -1)
    {
        ASSERT_EQ (join::lastError, Errc::TemporaryError) << join::lastError.message ();
    }
    ASSERT_TRUE (_client.waitConnected (_timeout)) << join::lastError.message ();
    ASSERT_TRUE ((_server = _acceptor.accept ()).connected ()) << join::lastError.message ();

    // tun thread
    ASSERT_EQ (ReactorThread::affinity (0), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::affinity (), 0);
    ASSERT_EQ (ReactorThread::priority (1), 0) << join::lastError.message ();
    ASSERT_EQ (ReactorThread::priority (), 1);
#ifdef JOIN_HAS_NUMA
    ASSERT_EQ (ReactorThread::mbind (0), 0) << join::lastError.message ();
#endif
    ASSERT_EQ (ReactorThread::mlock (), 0) << join::lastError.message ();
    ASSERT_GT (ReactorThread::handle (), 0) << join::lastError.message ();

    // add handler.
    ASSERT_EQ (ReactorThread::reactor ().addHandler (handle (), this), 0) << join::lastError.message ();

    // reset connection.
    struct linger sl{.l_onoff = 1, .l_linger = 0};

    ASSERT_EQ (setsockopt (_client.handle (), SOL_SOCKET, SO_LINGER, &sl, sizeof (sl)), 0) << strerror (errno);
    _client.close ();

    // wait for the onError notification.
    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_TRUE (_cond.timedWait (lock, std::chrono::milliseconds (_timeout), [&] () {
            return _event == "onError";
        }));
        _event.clear ();
    }
}

/**
 * @brief accumulator used to test timers calling a method.
 */
struct Accumulator
{
    /**
     * @brief add a value to the total.
     * @param value value to add.
     */
    void add (int value)
    {
        total += value;
    }

    /// accumulated total.
    std::atomic<int> total{0};
};

/**
 * @brief Test wheel.
 */
TEST_F (ReactorTest, wheel)
{
    Reactor reactor;
    Accumulator accumulator;
    std::atomic<int> before{0}, after{0}, inside{0}, count{0};
    std::atomic<int64_t> elapsed{0};

    ASSERT_GT (reactor.wheel ().setOneShot (10ms,
                                            [&before] () {
                                                ++before;
                                            }),
               0);

    ssize_t idle = reactor.wheel ().setOneShot (10ms, [] () {
    });
    ASSERT_GT (idle, 0);
    ASSERT_EQ (reactor.wheel ().cancel (idle, true), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    Thread th ([&reactor] () {
        reactor.run ();
    });
    while (!reactor.isRunning ())
    {
    }

    std::this_thread::sleep_for (50ms);
    EXPECT_EQ (before, 1);

    const auto origin = std::chrono::steady_clock::now ();
    ASSERT_GT (reactor.wheel ().setOneShot (30ms,
                                            [&after, &elapsed, origin] () {
                                                elapsed = std::chrono::duration_cast<std::chrono::microseconds> (
                                                              std::chrono::steady_clock::now () - origin)
                                                              .count ();
                                                ++after;
                                            }),
               0);

    Reactor::InvokeHandler fn = [&reactor, &inside] () {
        reactor.wheel ().setOneShot (10ms, [&inside] () {
            ++inside;
        });
        return 0;
    };
    ASSERT_EQ (reactor.invoke (&fn), 0) << join::lastError.message ();

    ASSERT_GT (reactor.wheel ().setOneShot (10ms, &Accumulator::add, &accumulator, 2), 0);

    std::this_thread::sleep_for (100ms);
    EXPECT_EQ (after, 1);
    EXPECT_GE (elapsed, 30000);
    EXPECT_EQ (inside, 1);
    EXPECT_EQ (accumulator.total, 2);

    // armed from the reactor thread with an empty wheel.
    ASSERT_EQ (reactor.invoke (&fn), 0) << join::lastError.message ();
    std::this_thread::sleep_for (30ms);
    EXPECT_EQ (inside, 2);

    int id = -1;
    Reactor::InvokeHandler interval = [&reactor, &count, &id] () {
        id = reactor.wheel ().setInterval (5ms, [&count] () {
            ++count;
        });
        return 0;
    };
    ASSERT_EQ (reactor.invoke (&interval), 0) << join::lastError.message ();
    ASSERT_GT (id, 0);
    std::this_thread::sleep_for (100ms);
    ASSERT_EQ (reactor.wheel ().cancel (id, true), 0) << join::lastError.message ();
    const int fired = count;
    EXPECT_GT (fired, 10);
    std::this_thread::sleep_for (50ms);
    EXPECT_EQ (count, fired);

    id = reactor.wheel ().setOneShot (50ms, [&count] () {
        ++count;
    });
    ASSERT_GT (id, 0);
    ASSERT_EQ (reactor.wheel ().cancel (id, true), 0) << join::lastError.message ();
    std::this_thread::sleep_for (100ms);
    EXPECT_EQ (count, fired);
    ASSERT_EQ (reactor.wheel ().cancel (id), -1);
    ASSERT_EQ (join::lastError, Errc::NotFound);

    id = reactor.wheel ().setOneShot (std::chrono::nanoseconds::max (), [&count] () {
        ++count;
    });
    ASSERT_GT (id, 0);
    std::this_thread::sleep_for (10ms);
    ASSERT_EQ (reactor.invoke (&fn), 0) << join::lastError.message ();
    std::this_thread::sleep_for (30ms);
    EXPECT_EQ (inside, 3);
    EXPECT_EQ (count, fired);
    ASSERT_EQ (reactor.wheel ().cancel (id, true), 0) << join::lastError.message ();

    reactor.stop ();
    th.join ();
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
