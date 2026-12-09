/**
 * MIT License
 *
 * Copyright (c) 2023 Mathieu Rabine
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

#ifndef JOIN_CORE_FILESYSTEM_HPP
#define JOIN_CORE_FILESYSTEM_HPP

// libjoin.
#include <join/error.hpp>
#include <join/utils.hpp>
#include <join/clock.hpp>
#include <join/file.hpp>

// C++.
#include <system_error>
#include <string_view>
#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <chrono>

// C.
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <ctime>

namespace join
{
    namespace details
    {
        /**
         * @brief remove the last segment of a path.
         * @param path path to truncate.
         * @param size current path length.
         * @return new path length.
         */
        inline size_t removeLastSegment (const std::string& path, size_t size) noexcept
        {
            size_t pos = std::string_view (path.data (), size).rfind ('/');
            if (pos == std::string_view::npos)
            {
                return 0;
            }

            return pos;
        }
    }

    /**
     * @brief get base path of the specified file.
     * @param filepath path to parse.
     * @return base path of the specified file.
     */
    inline std::string base (std::string_view filepath)
    {
        size_t pos = filepath.rfind ("/");

        if (pos == std::string_view::npos)
            return {};
        else
            return std::string (filepath.substr (0, pos + 1));
    }

    /**
     * @brief get file name of the specified file.
     * @param filepath path to parse.
     * @return The file name of the specified file.
     */
    inline std::string filename (std::string_view filepath)
    {
        size_t pos = filepath.rfind ("/");

        if (pos == std::string_view::npos)
            return std::string (filepath);
        else
            return std::string (filepath.substr (pos + 1));
    }

    /**
     * @brief get extension of the file specified.
     * @param filepath path to parse.
     * @return The extension of the specified file.
     */
    inline std::string extension (std::string_view filepath)
    {
        size_t pos = filepath.rfind (".");

        if (pos == std::string_view::npos)
            return {};
        else
            return std::string (filepath.substr (pos + 1));
    }

    /**
     * @brief get mime type of the specified file.
     * @param filepath path to parse.
     * @return mime type of the specified file.
     */
    inline std::string_view mime (std::string_view filepath) noexcept
    {
        static constexpr std::pair<std::string_view, std::string_view> types[] = {
            {"bmp", "image/bmp"},
            {"bz2", "application/x-bzip"},
            {"css", "text/css"},
            {"gif", "image/gif"},
            {"gz", "application/x-gzip"},
            {"gzip", "application/x-gzip"},
            {"htm", "text/html"},
            {"html", "text/html"},
            {"ico", "image/x-icon"},
            {"jpe", "image/jpg"},
            {"jpeg", "image/jpeg"},
            {"jpg", "image/jpeg"},
            {"js", "application/javascript"},
            {"json", "application/json"},
            {"less", "text/css"},
            {"mp3", "audio/mpeg"},
            {"mp4", "audio/mp4"},
            {"pdf", "application/pdf"},
            {"png", "image/png"},
            {"properties", "text/x-java-properties"},
            {"rar", "application/x-rar-compressed"},
            {"svg", "image/svg+xml"},
            {"tar", "application/x-tar"},
            {"tb2", "application/x-bzip"},
            {"tbz2", "application/x-bzip"},
            {"tif", "image/tiff"},
            {"tiff", "image/tiff"},
            {"tpl", "application/vnd.groove-tool-template"},
            {"txt", "text/plain"},
            {"woff", "application/font-woff"},
            {"woff2", "application/font-woff2"},
            {"xbm", "image/xbm"},
            {"xml", "text/xml"},
            {"zip", "application/zip"},
        };
        static_assert (std::is_sorted (std::begin (types), std::end (types)), "mime types must be sorted");

        size_t pos = filepath.rfind ('.');
        if (pos != std::string_view::npos)
        {
            std::string_view suffix = filepath.substr (pos + 1);
            auto it =
                std::lower_bound (std::begin (types), std::end (types), suffix,
                                  [] (const std::pair<std::string_view, std::string_view>& type, std::string_view key) {
                                      return type.first < key;
                                  });
            if ((it != std::end (types)) && (it->first == suffix))
            {
                return it->second;
            }
        }

        return "application/octet-stream";
    }

    /**
     * @brief check if the file specified exists.
     * @param filepath Path to the file to examine.
     * @return true if file exists, false otherwise.
     */
    inline bool exists (const std::string& filepath)
    {
        struct stat status;
        return stat (filepath.c_str (), &status) == 0;
    }

    /**
     * @brief check if the file specified is readable.
     * @param filepath path of the file to examine.
     * @return true if readable, false otherwise.
     */
    inline bool readable (const std::string& filepath) noexcept
    {
        return ::access (filepath.c_str (), R_OK) == 0;
    }

    /**
     * @brief check if the file specified is writable.
     * @param filepath path of the file to examine.
     * @return true if writable, false otherwise.
     */
    inline bool writable (const std::string& filepath) noexcept
    {
        return ::access (filepath.c_str (), W_OK) == 0;
    }

    /**
     * @brief check if the file specified is executable.
     * @param filepath path of the file to examine.
     * @return true if executable, false otherwise.
     */
    inline bool executable (const std::string& filepath) noexcept
    {
        return ::access (filepath.c_str (), X_OK) == 0;
    }

    /**
     * @brief get the size of the file specified.
     * @param filepath path of the file to examine.
     * @return file size, -1 on failure.
     */
    inline int64_t size (const std::string& filepath) noexcept
    {
        struct stat status;
        if (::stat (filepath.c_str (), &status) == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            return -1;
        }

        return static_cast<int64_t> (status.st_size);
    }

    /**
     * @brief get the last access time of the file specified.
     * @param filepath path of the file to examine.
     * @return last access time, epoch on failure.
     */
    inline std::chrono::system_clock::time_point accessTime (const std::string& filepath) noexcept
    {
        struct stat status;
        if (::stat (filepath.c_str (), &status) == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            return {};
        }

        return toTimePoint (status.st_atim);
    }

    /**
     * @brief get the last modification time of the file specified.
     * @param filepath path of the file to examine.
     * @return last modification time, epoch on failure.
     */
    inline std::chrono::system_clock::time_point modifTime (const std::string& filepath) noexcept
    {
        struct stat status;
        if (::stat (filepath.c_str (), &status) == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            return {};
        }

        return toTimePoint (status.st_mtim);
    }

    /**
     * @brief copy the file specified.
     * @param filepath path of the file to copy.
     * @param newpath path of the copy.
     * @return 0 on success, -1 on failure.
     */
    inline int copy (const std::string& filepath, const std::string& newpath) noexcept
    {
        File file;
        if (file.open (filepath.c_str (), O_RDONLY | O_CLOEXEC) == -1)
        {
            return -1;
        }

        return file.copy (newpath);
    }

    /**
     * @brief rename the file specified.
     * @param filepath path of the file to rename.
     * @param newpath new path of the file.
     * @return 0 on success, -1 on failure.
     */
    inline int rename (const std::string& filepath, const std::string& newpath) noexcept
    {
        if (::rename (filepath.c_str (), newpath.c_str ()) == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            return -1;
        }

        return 0;
    }

    /**
     * @brief remove the file specified.
     * @param filepath path of the file to remove.
     * @return 0 on success, -1 on failure.
     */
    inline int remove (const std::string& filepath) noexcept
    {
        if (::unlink (filepath.c_str ()) == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            return -1;
        }

        return 0;
    }

    /**
     * @brief create a symbolic link to the file specified.
     * @param filepath path of the file to link.
     * @param linkpath path of the symbolic link.
     * @return 0 on success, -1 on failure.
     */
    inline int symlink (const std::string& filepath, const std::string& linkpath) noexcept
    {
        if (::symlink (filepath.c_str (), linkpath.c_str ()) == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            return -1;
        }

        return 0;
    }

    /**
     * @brief create a hard link to the file specified.
     * @param filepath path of the file to link.
     * @param linkpath path of the hard link.
     * @return 0 on success, -1 on failure.
     */
    inline int hardlink (const std::string& filepath, const std::string& linkpath) noexcept
    {
        if (::link (filepath.c_str (), linkpath.c_str ()) == -1)
        {
            lastError = std::error_code (errno, std::generic_category ());
            return -1;
        }

        return 0;
    }

    /**
     * @brief get the canonical absolute path of the file specified.
     * @param filepath path to canonicalize.
     * @return canonical path, empty on failure.
     */
    inline std::string canonicalize (const std::string& filepath)
    {
        File file;
        if (file.open (filepath.c_str (), O_PATH | O_CLOEXEC) == -1)
        {
            return {};
        }

        return file.path ();
    }

    /**
     * @brief normalize a path, collapsing separators and removing dot segments.
     * @param filepath path to normalize.
     * @return normalized path.
     */
    inline std::string normalize (std::string_view filepath)
    {
        std::string path (filepath);
        size_t w = 0;

        for (size_t r = 0; r < path.size (); ++r)
        {
            if ((path[r] != '/') || (w == 0) || (path[w - 1] != '/'))
            {
                path[w++] = path[r];
            }
        }

        path.resize (w);
        w = 0;

        size_t r = 0;
        while (r < path.size ())
        {
            std::string_view input (path.data () + r, path.size () - r);

            if (input.starts_with ("../"))
            {
                r += 3;
            }
            else if (input.starts_with ("./") || input.starts_with ("/./"))
            {
                r += 2;
            }
            else if (input == "/.")
            {
                r += 1;
                path[r] = '/';
            }
            else if (input.starts_with ("/../"))
            {
                r += 3;
                w = details::removeLastSegment (path, w);
            }
            else if (input == "/..")
            {
                r += 2;
                path[r] = '/';
                w = details::removeLastSegment (path, w);
            }
            else if (input.find_first_not_of ('.') == std::string_view::npos)
            {
                r = path.size ();
            }
            else
            {
                size_t start = r;
                if (path[r] == '/')
                {
                    ++start;
                }

                size_t next = path.find ('/', start);
                if (next == std::string::npos)
                {
                    next = path.size ();
                }

                while (r < next)
                {
                    path[w++] = path[r++];
                }
            }
        }

        path.resize (w);

        return path;
    }
}

#endif
