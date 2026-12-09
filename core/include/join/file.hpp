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

#ifndef JOIN_CORE_FILE_HPP
#define JOIN_CORE_FILE_HPP

// C++.
#include <string_view>
#include <string>
#include <chrono>

// C.
#include <sys/types.h>
#include <fcntl.h>
#include <cstdint>
#include <cstddef>

namespace join
{
    /**
     * @brief file class.
     */
    class File final
    {
    public:
        /**
         * @brief create instance.
         */
        File () noexcept = default;

        /**
         * @brief create instance opening the given file.
         * @param path file path.
         * @param flags open flags.
         * @param mode file mode if created.
         */
        File (const char* path, int flags = O_RDWR | O_CLOEXEC, mode_t mode = 0644) noexcept;

        /**
         * @brief create instance adopting an already opened file.
         * @param fd file descriptor to adopt.
         */
        explicit File (int fd) noexcept;

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        File (const File& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        File& operator= (const File& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        File (File&& other) noexcept;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        File& operator= (File&& other) noexcept;

        /**
         * @brief destroy instance.
         */
        ~File ();

        /**
         * @brief open the given file.
         * @param path file path.
         * @param flags open flags.
         * @param mode file mode if created.
         * @return 0 on success, -1 on failure.
         */
        int open (const char* path, int flags = O_RDWR | O_CLOEXEC, mode_t mode = 0644) noexcept;

        /**
         * @brief close the file.
         */
        void close () noexcept;

        /**
         * @brief read data at the given offset.
         * @param data buffer used to store the data read.
         * @param maxSize maximum number of bytes to read.
         * @param offset file offset.
         * @return number of bytes read, -1 on failure.
         */
        ssize_t read (char* data, size_t maxSize, uint64_t offset = 0) noexcept;

        /**
         * @brief write data at the given offset.
         * @param data data to write.
         * @param size number of bytes to write.
         * @param offset file offset.
         * @return number of bytes written, -1 on failure.
         */
        ssize_t write (const char* data, size_t size, uint64_t offset = 0) noexcept;

        /**
         * @brief synchronize the file with its storage device.
         * @param dataOnly synchronize data only, as fdatasync.
         * @return 0 on success, -1 on failure.
         */
        int fsync (bool dataOnly = false) noexcept;

        /**
         * @brief get the file size.
         * @return file size, -1 on failure.
         */
        int64_t size () const noexcept;

        /**
         * @brief change the file permissions.
         * @param mode file mode.
         * @return 0 on success, -1 on failure.
         */
        int permissions (mode_t mode) noexcept;

        /**
         * @brief get the file path.
         * @return file path, empty on failure.
         */
        std::string path () const;

        /**
         * @brief get the file path into a buffer.
         * @param buffer buffer receiving the path.
         * @param size buffer size.
         * @return path length, -1 on failure.
         */
        ssize_t path (char* buffer, size_t size) const noexcept;

        /**
         * @brief get the file base path.
         * @return file base path, empty on failure.
         */
        std::string base () const;

        /**
         * @brief get the file name.
         * @return file name, empty on failure.
         */
        std::string filename () const;

        /**
         * @brief get the file extension.
         * @return file extension, empty on failure.
         */
        std::string extension () const;

        /**
         * @brief get the file mime type.
         * @return file mime type.
         */
        std::string_view mime () const noexcept;

        /**
         * @brief check if the file exists.
         * @return true if the file exists, false otherwise.
         */
        bool exists () const noexcept;

        /**
         * @brief check if the file is readable.
         * @return true if readable, false otherwise.
         */
        bool readable () const noexcept;

        /**
         * @brief check if the file is writable.
         * @return true if writable, false otherwise.
         */
        bool writable () const noexcept;

        /**
         * @brief check if the file is executable.
         * @return true if executable, false otherwise.
         */
        bool executable () const noexcept;

        /**
         * @brief get the file last access time.
         * @return last access time, epoch on failure.
         */
        std::chrono::system_clock::time_point accessTime () const noexcept;

        /**
         * @brief get the file last modification time.
         * @return last modification time, epoch on failure.
         */
        std::chrono::system_clock::time_point modifTime () const noexcept;

        /**
         * @brief copy the file.
         * @param newpath path of the copy.
         * @return 0 on success, -1 on failure.
         */
        int copy (const std::string& newpath) const noexcept;

        /**
         * @brief rename the file.
         * @param newpath new path of the file.
         * @return 0 on success, -1 on failure.
         */
        int rename (const std::string& newpath) noexcept;

        /**
         * @brief remove and close the file.
         * @return 0 on success, -1 on failure.
         */
        int remove () noexcept;

        /**
         * @brief create a symbolic link to the file.
         * @param linkpath path of the symbolic link.
         * @return 0 on success, -1 on failure.
         */
        int symlink (const std::string& linkpath) const noexcept;

        /**
         * @brief create a hard link to the file.
         * @param linkpath path of the hard link.
         * @return 0 on success, -1 on failure.
         */
        int hardlink (const std::string& linkpath) const noexcept;

        /**
         * @brief check if the file is opened.
         * @return true if opened, false otherwise.
         */
        bool opened () const noexcept;

        /**
         * @brief get file native handle.
         * @return file native handle.
         */
        int handle () const noexcept;

    private:
        /// file descriptor.
        int _handle = -1;
    };
}

#endif
