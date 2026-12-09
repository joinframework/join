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
#include <join/filesystem.hpp>
#include <join/clock.hpp>
#include <join/error.hpp>
#include <join/file.hpp>

// C++.
#include <string_view>
#include <string>
#include <chrono>

// C.
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <climits>
#include <cstdio>
#include <cerrno>

using join::File;

// =========================================================================
//   CLASS     : File
//   METHOD    : File
// =========================================================================
File::File (const char* path, int flags, mode_t mode) noexcept
{
    open (path, flags, mode);
}

// =========================================================================
//   CLASS     : File
//   METHOD    : File
// =========================================================================
File::File (int fd) noexcept
: _handle (fd)
{
}

// =========================================================================
//   CLASS     : File
//   METHOD    : File
// =========================================================================
File::File (File&& other) noexcept
: _handle (other._handle)
{
    other._handle = -1;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : operator=
// =========================================================================
File& File::operator= (File&& other) noexcept
{
    close ();

    _handle = other._handle;
    other._handle = -1;

    return *this;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : ~File
// =========================================================================
File::~File ()
{
    close ();
}

// =========================================================================
//   CLASS     : File
//   METHOD    : open
// =========================================================================
int File::open (const char* path, int flags, mode_t mode) noexcept
{
    if (_handle != -1)
    {
        lastError = make_error_code (Errc::InUse);
        return -1;
    }

    _handle = ::open (path, flags, mode);
    if (_handle == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    return 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : close
// =========================================================================
void File::close () noexcept
{
    if (_handle != -1)
    {
        ::close (_handle);
        _handle = -1;
    }
}

// =========================================================================
//   CLASS     : File
//   METHOD    : read
// =========================================================================
ssize_t File::read (char* data, size_t maxSize, uint64_t offset) noexcept
{
    ssize_t n = ::pread (_handle, data, maxSize, static_cast<off_t> (offset));
    if (n == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
    }

    return n;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : write
// =========================================================================
ssize_t File::write (const char* data, size_t size, uint64_t offset) noexcept
{
    ssize_t n = ::pwrite (_handle, data, size, static_cast<off_t> (offset));
    if (n == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
    }

    return n;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : fsync
// =========================================================================
int File::fsync (bool dataOnly) noexcept
{
    int result = 0;

    if (dataOnly)
    {
        result = ::fdatasync (_handle);
    }
    else
    {
        result = ::fsync (_handle);
    }

    if (result == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
    }

    return result;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : size
// =========================================================================
int64_t File::size () const noexcept
{
    struct stat status;
    if (::fstat (_handle, &status) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    return static_cast<int64_t> (status.st_size);
}

// =========================================================================
//   CLASS     : File
//   METHOD    : permissions
// =========================================================================
int File::permissions (mode_t mode) noexcept
{
    if (::fchmod (_handle, mode) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    return 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : path
// =========================================================================
std::string File::path () const
{
    char result[PATH_MAX];

    ssize_t n = path (result, sizeof (result));
    if (n == -1)
    {
        return {};
    }

    return std::string (result, static_cast<size_t> (n));
}

// =========================================================================
//   CLASS     : File
//   METHOD    : path
// =========================================================================
ssize_t File::path (char* buffer, size_t size) const noexcept
{
    char link[32];
    ::snprintf (link, sizeof (link), "/proc/self/fd/%d", _handle);

    ssize_t n = ::readlink (link, buffer, size);
    if (n == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    if (static_cast<size_t> (n) == size)
    {
        lastError = std::make_error_code (std::errc::filename_too_long);
        return -1;
    }

    buffer[n] = '\0';

    return n;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : base
// =========================================================================
std::string File::base () const
{
    char buffer[PATH_MAX];
    ssize_t n = path (buffer, sizeof (buffer));
    if (n == -1)
    {
        return {};
    }

    return join::base (std::string_view (buffer, static_cast<size_t> (n)));
}

// =========================================================================
//   CLASS     : File
//   METHOD    : filename
// =========================================================================
std::string File::filename () const
{
    char buffer[PATH_MAX];
    ssize_t n = path (buffer, sizeof (buffer));
    if (n == -1)
    {
        return {};
    }

    return join::filename (std::string_view (buffer, static_cast<size_t> (n)));
}

// =========================================================================
//   CLASS     : File
//   METHOD    : extension
// =========================================================================
std::string File::extension () const
{
    char buffer[PATH_MAX];
    ssize_t n = path (buffer, sizeof (buffer));
    if (n == -1)
    {
        return {};
    }

    return join::extension (std::string_view (buffer, static_cast<size_t> (n)));
}

// =========================================================================
//   CLASS     : File
//   METHOD    : mime
// =========================================================================
std::string_view File::mime () const noexcept
{
    char buffer[PATH_MAX];
    ssize_t n = path (buffer, sizeof (buffer));
    if (n == -1)
    {
        n = 0;
    }

    return join::mime (std::string_view (buffer, static_cast<size_t> (n)));
}

// =========================================================================
//   CLASS     : File
//   METHOD    : exists
// =========================================================================
bool File::exists () const noexcept
{
    struct stat status;
    return (::fstat (_handle, &status) == 0) && (status.st_nlink > 0);
}

// =========================================================================
//   CLASS     : File
//   METHOD    : readable
// =========================================================================
bool File::readable () const noexcept
{
    int flags = ::fcntl (_handle, F_GETFL);
    if (flags == -1)
    {
        return false;
    }

    return (flags & O_ACCMODE) != O_WRONLY;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : writable
// =========================================================================
bool File::writable () const noexcept
{
    int flags = ::fcntl (_handle, F_GETFL);
    if (flags == -1)
    {
        return false;
    }

    return (flags & O_ACCMODE) != O_RDONLY;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : executable
// =========================================================================
bool File::executable () const noexcept
{
    return ::faccessat (_handle, "", X_OK, AT_EMPTY_PATH) == 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : accessTime
// =========================================================================
std::chrono::system_clock::time_point File::accessTime () const noexcept
{
    struct stat status;
    if (::fstat (_handle, &status) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return {};
    }

    return join::toTimePoint (status.st_atim);
}

// =========================================================================
//   CLASS     : File
//   METHOD    : modifTime
// =========================================================================
std::chrono::system_clock::time_point File::modifTime () const noexcept
{
    struct stat status;
    if (::fstat (_handle, &status) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return {};
    }

    return join::toTimePoint (status.st_mtim);
}

// =========================================================================
//   CLASS     : File
//   METHOD    : copy
// =========================================================================
int File::copy (const std::string& newpath) const noexcept
{
    struct stat status;
    if (::fstat (_handle, &status) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    int dst = ::open (newpath.c_str (), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, status.st_mode & 07777);
    if (dst == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    off_t offset = 0;
    off_t remaining = status.st_size;
    while (remaining > 0)
    {
        ssize_t n = ::copy_file_range (_handle, &offset, dst, nullptr, static_cast<size_t> (remaining), 0);
        if (n == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            ::close (dst);
            return -1;
        }

        if (n == 0)
        {
            break;  // LCOV_EXCL_LINE
        }

        remaining -= n;
    }

    ::close (dst);

    return 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : rename
// =========================================================================
int File::rename (const std::string& newpath) noexcept
{
    char current[PATH_MAX];
    if (path (current, sizeof (current)) == -1)
    {
        return -1;
    }

    if (::rename (current, newpath.c_str ()) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    return 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : remove
// =========================================================================
int File::remove () noexcept
{
    char current[PATH_MAX];
    if (path (current, sizeof (current)) == -1)
    {
        return -1;
    }

    if (::unlink (current) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    close ();

    return 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : symlink
// =========================================================================
int File::symlink (const std::string& linkpath) const noexcept
{
    char current[PATH_MAX];
    if (path (current, sizeof (current)) == -1)
    {
        return -1;
    }

    if (::symlink (current, linkpath.c_str ()) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    return 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : hardlink
// =========================================================================
int File::hardlink (const std::string& linkpath) const noexcept
{
    char link[32];
    ::snprintf (link, sizeof (link), "/proc/self/fd/%d", _handle);

    if (::linkat (AT_FDCWD, link, AT_FDCWD, linkpath.c_str (), AT_SYMLINK_FOLLOW) == -1)
    {
        lastError = std::error_code (errno, std::generic_category ());
        return -1;
    }

    return 0;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : opened
// =========================================================================
bool File::opened () const noexcept
{
    return _handle != -1;
}

// =========================================================================
//   CLASS     : File
//   METHOD    : handle
// =========================================================================
int File::handle () const noexcept
{
    return _handle;
}
