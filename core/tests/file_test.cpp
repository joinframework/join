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
#include <join/error.hpp>
#include <join/file.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <system_error>
#include <utility>
#include <string>
#include <chrono>

// C.
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstring>
#include <cerrno>

using join::Errc;
using join::File;

/**
 * @brief Class used to test the file API.
 */
class FileTest : public ::testing::Test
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
    }

    /**
     * @brief Tears down the test fixture.
     */
    void TearDown () override
    {
        ::unlink (_path.c_str ());
        ::unlink (_other.c_str ());
        ::unlink (_link.c_str ());
    }

    /// path.
    static const std::string _path;

    /// other path.
    static const std::string _other;

    /// link path.
    static const std::string _link;
};

const std::string FileTest::_path = "/tmp/file_test.txt";
const std::string FileTest::_other = "/tmp/file_test.other";
const std::string FileTest::_link = "/tmp/file_test.link";

/**
 * @brief Test create.
 */
TEST_F (FileTest, create)
{
    File file1;
    ASSERT_FALSE (file1.opened ());

    File file2 (_path.c_str ());
    ASSERT_TRUE (file2.opened ()) << join::lastError.message ();

    File file3 ("/nonexistent/file_test.dat");
    ASSERT_FALSE (file3.opened ());
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    int fd = ::open (_path.c_str (), O_RDWR | O_CLOEXEC);
    ASSERT_NE (fd, -1) << strerror (errno);
    File file4 (fd);
    ASSERT_TRUE (file4.opened ());
    ASSERT_EQ (file4.handle (), fd);
}

/**
 * @brief Test move.
 */
TEST_F (FileTest, move)
{
    File file1 (_path.c_str ());
    ASSERT_TRUE (file1.opened ()) << join::lastError.message ();
    int fd = file1.handle ();

    File file2 (std::move (file1));
    ASSERT_FALSE (file1.opened ());
    ASSERT_EQ (file2.handle (), fd);

    File file3 (_path.c_str ());
    ASSERT_TRUE (file3.opened ()) << join::lastError.message ();

    file3 = std::move (file2);
    ASSERT_FALSE (file2.opened ());
    ASSERT_EQ (file3.handle (), fd);
}

/**
 * @brief Test open.
 */
TEST_F (FileTest, open)
{
    File file;

    ASSERT_EQ (file.open ("/nonexistent/file_test.dat"), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_TRUE (file.opened ());

    ASSERT_EQ (file.open (_path.c_str ()), -1);
    ASSERT_EQ (join::lastError, Errc::InUse);
}

/**
 * @brief Test close.
 */
TEST_F (FileTest, close)
{
    File file (_path.c_str ());
    ASSERT_TRUE (file.opened ()) << join::lastError.message ();

    file.close ();
    ASSERT_FALSE (file.opened ());

    file.close ();
    ASSERT_FALSE (file.opened ());
}

/**
 * @brief Test read.
 */
TEST_F (FileTest, read)
{
    char data[16] = {};
    File file;

    ASSERT_EQ (file.read (data, sizeof (data)), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();

    ASSERT_EQ (file.read (data, 2), 2) << join::lastError.message ();
    ASSERT_EQ (std::string (data, 2), "ab");

    ASSERT_EQ (file.read (data, 2, 2), 2) << join::lastError.message ();
    ASSERT_EQ (std::string (data, 2), "cd");

    ASSERT_EQ (file.read (data, sizeof (data), 6), 0) << join::lastError.message ();
}

/**
 * @brief Test write.
 */
TEST_F (FileTest, write)
{
    char data[16] = {};
    File file;

    ASSERT_EQ (file.write ("XY", 2), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();

    ASSERT_EQ (file.write ("XY", 2), 2) << join::lastError.message ();
    ASSERT_EQ (file.write ("gh", 2, 6), 2) << join::lastError.message ();

    ASSERT_EQ (file.read (data, sizeof (data)), 8) << join::lastError.message ();
    ASSERT_EQ (std::string (data, 8), "XYcdefgh");
}

/**
 * @brief Test fsync.
 */
TEST_F (FileTest, fsync)
{
    File file;

    ASSERT_EQ (file.fsync (), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();

    ASSERT_EQ (file.fsync (), 0) << join::lastError.message ();
    ASSERT_EQ (file.fsync (true), 0) << join::lastError.message ();
}

/**
 * @brief Test size.
 */
TEST_F (FileTest, size)
{
    File file;

    ASSERT_EQ (file.size (), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.size (), 6);

    ASSERT_EQ (file.write ("gh", 2, 6), 2) << join::lastError.message ();
    ASSERT_EQ (file.size (), 8);
}

/**
 * @brief Test permissions.
 */
TEST_F (FileTest, permissions)
{
    File file;

    ASSERT_EQ (file.permissions (0444), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.permissions (0444), 0) << join::lastError.message ();

    struct stat status;
    ASSERT_EQ (::stat (_path.c_str (), &status), 0) << strerror (errno);
    ASSERT_EQ (status.st_mode & 0777, 0444);
}

/**
 * @brief Test path.
 */
TEST_F (FileTest, path)
{
    File file;
    char buffer[64];

    ASSERT_TRUE (file.path ().empty ());
    ASSERT_EQ (file.path (buffer, sizeof (buffer)), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.path (), _path);
    ASSERT_EQ (file.path (buffer, sizeof (buffer)), static_cast<ssize_t> (_path.size ()));
    ASSERT_STREQ (buffer, _path.c_str ());

    ASSERT_EQ (file.path (buffer, _path.size ()), -1);
    ASSERT_EQ (join::lastError, std::errc::filename_too_long);
}

/**
 * @brief Test base.
 */
TEST_F (FileTest, base)
{
    File file;
    ASSERT_TRUE (file.base ().empty ());

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.base (), "/tmp/");
}

/**
 * @brief Test filename.
 */
TEST_F (FileTest, filename)
{
    File file;
    ASSERT_TRUE (file.filename ().empty ());

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.filename (), "file_test.txt");
}

/**
 * @brief Test extension.
 */
TEST_F (FileTest, extension)
{
    File file;
    ASSERT_TRUE (file.extension ().empty ());

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.extension (), "txt");
}

/**
 * @brief Test mime.
 */
TEST_F (FileTest, mime)
{
    File file;
    ASSERT_EQ (file.mime (), "application/octet-stream");

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.mime (), "text/plain");
}

/**
 * @brief Test exists.
 */
TEST_F (FileTest, exists)
{
    File file;
    ASSERT_FALSE (file.exists ());

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_TRUE (file.exists ());

    ASSERT_EQ (::unlink (_path.c_str ()), 0) << strerror (errno);
    ASSERT_FALSE (file.exists ());
}

/**
 * @brief Test readable.
 */
TEST_F (FileTest, readable)
{
    File file;
    ASSERT_FALSE (file.readable ());

    ASSERT_EQ (file.open (_path.c_str (), O_RDONLY | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_TRUE (file.readable ());

    file.close ();
    ASSERT_EQ (file.open (_path.c_str (), O_WRONLY | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_FALSE (file.readable ());
}

/**
 * @brief Test writable.
 */
TEST_F (FileTest, writable)
{
    File file;
    ASSERT_FALSE (file.writable ());

    ASSERT_EQ (file.open (_path.c_str (), O_WRONLY | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_TRUE (file.writable ());

    file.close ();
    ASSERT_EQ (file.open (_path.c_str (), O_RDONLY | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_FALSE (file.writable ());
}

/**
 * @brief Test executable.
 */
TEST_F (FileTest, executable)
{
    File file;
    ASSERT_FALSE (file.executable ());

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_FALSE (file.executable ());

    ASSERT_EQ (file.permissions (0755), 0) << join::lastError.message ();
    ASSERT_TRUE (file.executable ());
}

/**
 * @brief Test accessTime.
 */
TEST_F (FileTest, accessTime)
{
    File file;
    ASSERT_EQ (file.accessTime (), std::chrono::system_clock::time_point ());
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_GT (file.accessTime (), std::chrono::system_clock::time_point ());
}

/**
 * @brief Test modifTime.
 */
TEST_F (FileTest, modifTime)
{
    File file;
    ASSERT_EQ (file.modifTime (), std::chrono::system_clock::time_point ());
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_GT (file.modifTime (), std::chrono::system_clock::time_point ());
}

/**
 * @brief Test copy.
 */
TEST_F (FileTest, copy)
{
    File file;
    ASSERT_EQ (file.copy (_other), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    ASSERT_EQ (file.open (_path.c_str (), O_WRONLY | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_EQ (file.copy (_other), -1);
    ASSERT_EQ (join::lastError, std::errc::bad_file_descriptor);

    file.close ();
    ASSERT_EQ (file.open (_path.c_str (), O_RDONLY | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_EQ (file.copy ("/nonexistent/file_test.txt"), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.copy (_other), 0) << join::lastError.message ();
    File other (_other.c_str (), O_RDONLY | O_CLOEXEC);
    char data[6];
    ASSERT_EQ (other.read (data, sizeof (data)), 6) << join::lastError.message ();
    ASSERT_EQ (std::string (data, sizeof (data)), "abcdef");
}

/**
 * @brief Test rename.
 */
TEST_F (FileTest, rename)
{
    File file;
    ASSERT_EQ (file.rename (_other), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.rename ("/nonexistent/file_test.txt"), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.rename (_other), 0) << join::lastError.message ();
    ASSERT_EQ (file.path (), _other);
    ASSERT_EQ (::access (_path.c_str (), F_OK), -1);
}

/**
 * @brief Test remove.
 */
TEST_F (FileTest, remove)
{
    File file;
    ASSERT_EQ (file.remove (), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.remove (), 0) << join::lastError.message ();
    ASSERT_FALSE (file.opened ());
    ASSERT_EQ (::access (_path.c_str (), F_OK), -1);

    ASSERT_EQ (file.open (_path.c_str (), O_RDWR | O_CREAT | O_CLOEXEC), 0) << join::lastError.message ();
    ASSERT_EQ (::unlink (_path.c_str ()), 0) << strerror (errno);
    ASSERT_EQ (file.remove (), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);
    ASSERT_TRUE (file.opened ());
}

/**
 * @brief Test symlink.
 */
TEST_F (FileTest, symlink)
{
    File file;
    ASSERT_EQ (file.symlink (_link), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (file.symlink (_link), 0) << join::lastError.message ();

    char target[64];
    ssize_t n = ::readlink (_link.c_str (), target, sizeof (target));
    ASSERT_NE (n, -1) << strerror (errno);
    ASSERT_EQ (std::string (target, static_cast<size_t> (n)), _path);

    ASSERT_EQ (file.symlink (_link), -1);
    ASSERT_EQ (join::lastError, std::errc::file_exists);
}

/**
 * @brief Test hardlink.
 */
TEST_F (FileTest, hardlink)
{
    File file;
    ASSERT_EQ (file.hardlink (_link), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_EQ (::rename (_path.c_str (), _other.c_str ()), 0) << strerror (errno);
    ASSERT_EQ (file.hardlink (_link), 0) << join::lastError.message ();

    struct stat status;
    ASSERT_EQ (::stat (_link.c_str (), &status), 0) << strerror (errno);
    ASSERT_EQ (status.st_nlink, 2);
}

/**
 * @brief Test opened.
 */
TEST_F (FileTest, opened)
{
    File file;
    ASSERT_FALSE (file.opened ());

    ASSERT_EQ (file.open (_path.c_str ()), 0) << join::lastError.message ();
    ASSERT_TRUE (file.opened ());

    file.close ();
    ASSERT_FALSE (file.opened ());
}

/**
 * @brief Test handle.
 */
TEST_F (FileTest, handle)
{
    File file;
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
