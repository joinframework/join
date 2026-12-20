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
#include <join/async_file.hpp>
#include <join/condition.hpp>
#include <join/proactor.hpp>
#include <join/memory.hpp>
#include <join/error.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <system_error>
#include <limits>
#include <string>
#include <chrono>

// C.
#include <unistd.h>
#include <fcntl.h>
#include <cstring>
#include <cerrno>

using join::Errc;
using join::Mutex;
using join::Condition;
using join::ScopedLock;
using join::Proactor;
using join::ProactorThread;
using join::LocalMem;
using join::AsyncFile;

/**
 * @brief Class used to test the asynchronous file API.
 */
class AsyncFileTest : public ::testing::Test
{
protected:
    /**
     * @brief Sets up the test fixture.
     */
    void SetUp () override
    {
        int fd = ::open (_path.c_str (), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        ASSERT_NE (fd, -1) << strerror (errno);
        ASSERT_EQ (::write (fd, "abcdef", 6), 6) << strerror (errno);
        ::close (fd);

        ScopedLock<Mutex> lock (_mut);

        _code = {};
        _completions = 0;
        _transferred = 0;
        ::memset (_buf, 0, sizeof (_buf));
    }

    /**
     * @brief Tears down the test fixture.
     */
    void TearDown () override
    {
        ::unlink (_path.c_str ());
    }

    /**
     * @brief report a read or write completion to the test thread.
     * @param ec error reported by the file.
     * @param size number of bytes transferred.
     */
    static void onTransfer (const std::error_code& ec, size_t size)
    {
        ScopedLock<Mutex> lock (_mut);

        _code = ec;
        _transferred = size;
        ++_completions;
        _cond.signal ();
    }

    /**
     * @brief report a fsync completion to the test thread.
     * @param ec error reported by the file.
     */
    static void onFsync (const std::error_code& ec)
    {
        ScopedLock<Mutex> lock (_mut);

        _code = ec;
        ++_completions;
        _cond.signal ();
    }

    /**
     * @brief wait for the given number of completions.
     * @param count number of completions to wait for.
     * @return true if reached, false on timeout.
     */
    static bool waitCompletions (int count)
    {
        ScopedLock<Mutex> lock (_mut);

        return _cond.timedWait (lock, _timeout, [count] () {
            return _completions >= count;
        });
    }

    /**
     * @brief read the file content.
     * @return file content.
     */
    static std::string content ()
    {
        char data[64] = {};

        int fd = ::open (_path.c_str (), O_RDONLY | O_CLOEXEC);
        ssize_t n = ::read (fd, data, sizeof (data));
        ::close (fd);

        if (n <= 0)
        {
            return {};
        }

        return std::string (data, static_cast<size_t> (n));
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
    static char _buf[64];

    /// path.
    static const std::string _path;

    /// timeout.
    static const std::chrono::milliseconds _timeout;
};

Mutex AsyncFileTest::_mut;
Condition AsyncFileTest::_cond;
std::error_code AsyncFileTest::_code;
int AsyncFileTest::_completions = 0;
size_t AsyncFileTest::_transferred = 0;
char AsyncFileTest::_buf[64] = {};
const std::string AsyncFileTest::_path = "/tmp/asyncfile_test.dat";
const std::chrono::milliseconds AsyncFileTest::_timeout{1000};

/**
 * @brief Test create.
 */
TEST_F (AsyncFileTest, create)
{
    AsyncFile file1;
    ASSERT_FALSE (file1.opened ());

    AsyncFile file2 (_path.c_str ());
    ASSERT_TRUE (file2.opened ()) << join::lastError.message ();

    AsyncFile file3 ("/nonexistent/asyncfile_test.dat");
    ASSERT_FALSE (file3.opened ());
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    int fd = ::open (_path.c_str (), O_RDWR | O_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);
    AsyncFile file4 (fd);
    ASSERT_TRUE (file4.opened ());
    ASSERT_EQ (file4.handle (), fd);

    AsyncFile file5 (-1);
    ASSERT_FALSE (file5.opened ());

    LocalMem::SlabAllocator<16, 128> allocator;

    AsyncFile file6 (allocator);
    ASSERT_FALSE (file6.opened ());

    AsyncFile file7 (_path.c_str (), allocator);
    ASSERT_TRUE (file7.opened ()) << join::lastError.message ();
    ASSERT_EQ (file7.asyncWrite (onTransfer, "gh", 2, 6), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (1));
    ASSERT_FALSE (_code) << _code.message ();
    ASSERT_EQ (_transferred, 2);

    fd = ::open (_path.c_str (), O_RDWR | O_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);
    AsyncFile file8 (fd, allocator);
    ASSERT_TRUE (file8.opened ());
    ASSERT_EQ (file8.handle (), fd);
}

/**
 * @brief Test open.
 */
TEST_F (AsyncFileTest, open)
{
    AsyncFile file;

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_TRUE (file.opened ());

    ASSERT_EQ (file.open (_path.c_str ()), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);

    file.close ();

    ASSERT_EQ (file.open ("/nonexistent/asyncfile_test.dat"), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);
    ASSERT_FALSE (file.opened ());

    ASSERT_EQ (file.open (_path.c_str (), O_RDONLY | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_TRUE (file.opened ());
}

/**
 * @brief Test close.
 */
TEST_F (AsyncFileTest, close)
{
    AsyncFile file1 (_path.c_str ());
    ASSERT_TRUE (file1.opened ()) << join::lastError.message ();

    ASSERT_EQ (file1.asyncWrite (onTransfer, "gh", 2, 6), 0) << join::lastError.message ();
    file1.close ();
    ASSERT_FALSE (file1.opened ());

    {
        ScopedLock<Mutex> lock (_mut);
        ASSERT_EQ (_completions, 1);
        ASSERT_FALSE (_code) << _code.message ();
    }

    file1.close ();
    ASSERT_FALSE (file1.opened ());

    AsyncFile file2 (_path.c_str ());
    ASSERT_TRUE (file2.opened ()) << join::lastError.message ();

    Proactor::InvokeHandler fn = [&file2] () {
        file2.close ();
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&fn), 0) << join::lastError.message ();
    ASSERT_FALSE (file2.opened ());

    Proactor stopped;
    AsyncFile file3 (_path.c_str (), O_RDWR | O_CLOEXEC, 0644, stopped);
    ASSERT_TRUE (file3.opened ()) << join::lastError.message ();
    file3.close ();
    ASSERT_FALSE (file3.opened ());
}

/**
 * @brief Test asyncRead.
 */
TEST_F (AsyncFileTest, asyncRead)
{
    AsyncFile file;

    ASSERT_EQ (file.asyncRead (onTransfer, _buf, sizeof (_buf), 0), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();

    ASSERT_EQ (file.asyncRead (onTransfer, _buf, size_t (std::numeric_limits<uint32_t>::max ()) + 1, 0), -1);
    ASSERT_EQ (join::lastError, std::errc::message_size);

    ASSERT_EQ (file.asyncRead (onTransfer, _buf, 2, 2), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (1));
    ASSERT_FALSE (_code) << _code.message ();
    ASSERT_EQ (_transferred, 2);
    ASSERT_EQ (std::string (_buf, 2), "cd");

    ASSERT_EQ (file.asyncRead (onTransfer, _buf, sizeof (_buf), 6), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (2));
    ASSERT_FALSE (_code) << _code.message ();
    ASSERT_EQ (_transferred, 0);

    int failed = 0;
    std::error_code error;
    Proactor::InvokeHandler fn = [&file, &failed, &error] () {
        for (int i = 0; i < 17; ++i)
        {
            if (file.asyncRead (onTransfer, _buf, 1, 0) == -1)
            {
                error = join::lastError;
                ++failed;
            }
        }
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&fn), 0) << join::lastError.message ();
    ASSERT_EQ (failed, 1);
    ASSERT_EQ (error, Errc::OutOfMemory);
    ASSERT_TRUE (waitCompletions (18));

    ASSERT_EQ (file.asyncRead (onTransfer, reinterpret_cast<char*> (8), 2, 0), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (19));
    ASSERT_EQ (_code, std::errc::bad_address);

    AsyncFile wronly (_path.c_str (), O_WRONLY | O_CLOEXEC);
    ASSERT_TRUE (wronly.opened ()) << join::lastError.message ();
    ASSERT_EQ (wronly.asyncRead (onTransfer, _buf, sizeof (_buf), 0), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (20));
    ASSERT_EQ (_code, std::errc::bad_file_descriptor);
}

/**
 * @brief Test asyncWrite.
 */
TEST_F (AsyncFileTest, asyncWrite)
{
    AsyncFile file;

    ASSERT_EQ (file.asyncWrite (onTransfer, "XY", 2, 0), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();

    ASSERT_EQ (file.asyncWrite (onTransfer, "XY", size_t (std::numeric_limits<uint32_t>::max ()) + 1, 0), -1);
    ASSERT_EQ (join::lastError, std::errc::message_size);

    ASSERT_EQ (file.asyncWrite (onTransfer, "XY", 2, 2), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (1));
    ASSERT_FALSE (_code) << _code.message ();
    ASSERT_EQ (_transferred, 2);
    ASSERT_EQ (content (), "abXYef");

    ASSERT_EQ (file.asyncWrite (onTransfer, "gh", 2, 6), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (2));
    ASSERT_FALSE (_code) << _code.message ();
    ASSERT_EQ (_transferred, 2);
    ASSERT_EQ (content (), "abXYefgh");

    int failed = 0;
    std::error_code error;
    Proactor::InvokeHandler fn = [&file, &failed, &error] () {
        for (int i = 0; i < 17; ++i)
        {
            if (file.asyncWrite (onTransfer, "a", 1, 0) == -1)
            {
                error = join::lastError;
                ++failed;
            }
        }
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&fn), 0) << join::lastError.message ();
    ASSERT_EQ (failed, 1);
    ASSERT_EQ (error, Errc::OutOfMemory);
    ASSERT_TRUE (waitCompletions (18));

    AsyncFile rdonly (_path.c_str (), O_RDONLY | O_CLOEXEC);
    ASSERT_TRUE (rdonly.opened ()) << join::lastError.message ();
    ASSERT_EQ (rdonly.asyncWrite (onTransfer, "XY", 2, 0), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (19));
    ASSERT_EQ (_code, std::errc::bad_file_descriptor);
}

/**
 * @brief Test asyncFsync.
 */
TEST_F (AsyncFileTest, asyncFsync)
{
    AsyncFile file;

    ASSERT_EQ (file.asyncFsync (onFsync), -1);
    ASSERT_EQ (join::lastError, Errc::OperationFailed);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();

    ASSERT_EQ (file.asyncFsync (onFsync), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (1));
    ASSERT_FALSE (_code) << _code.message ();

    ASSERT_EQ (file.asyncFsync (onFsync, true), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (2));
    ASSERT_FALSE (_code) << _code.message ();

    int failed = 0;
    std::error_code error;
    Proactor::InvokeHandler fn = [&file, &failed, &error] () {
        for (int i = 0; i < 17; ++i)
        {
            if (file.asyncFsync (onFsync) == -1)
            {
                error = join::lastError;
                ++failed;
            }
        }
        return 0;
    };
    ASSERT_EQ (ProactorThread::proactor ().invoke (&fn), 0) << join::lastError.message ();
    ASSERT_EQ (failed, 1);
    ASSERT_EQ (error, Errc::OutOfMemory);
    ASSERT_TRUE (waitCompletions (18));

    int fds[2];
    ASSERT_EQ (::pipe (fds), 0);
    AsyncFile pipe (fds[0]);
    ASSERT_EQ (pipe.asyncFsync (onFsync), 0) << join::lastError.message ();
    ASSERT_TRUE (waitCompletions (19));
    ASSERT_EQ (_code, std::errc::invalid_argument);
    ::close (fds[1]);
}

/**
 * @brief Test opened.
 */
TEST_F (AsyncFileTest, opened)
{
    AsyncFile file;
    ASSERT_FALSE (file.opened ());

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_TRUE (file.opened ());

    file.close ();
    ASSERT_FALSE (file.opened ());
}

/**
 * @brief Test handle.
 */
TEST_F (AsyncFileTest, handle)
{
    AsyncFile file;
    ASSERT_EQ (file.handle (), -1);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_NE (file.handle (), -1);

    file.close ();
    ASSERT_EQ (file.handle (), -1);
}

/**
 * @brief main function.
 */
int main (int argc, char** argv)
{
    testing::InitGoogleTest (&argc, argv);
    return RUN_ALL_TESTS ();
}
