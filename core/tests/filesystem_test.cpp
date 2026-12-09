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

// libjoin.
#include <join/filesystem.hpp>

// Libraries.
#include <gtest/gtest.h>

// C++.
#include <iterator>
#include <fstream>
#include <chrono>

// C.
#include <sys/stat.h>
#include <unistd.h>

class FileSystem : public ::testing::Test
{
public:
    /**
     * @brief tear down test case.
     */
    static void TearDownTestCase ()
    {
        // remove all files before ending the test.
        ::remove (path.c_str ());
        ::remove (copy.c_str ());
        ::remove (other.c_str ());
        ::remove (sym.c_str ());
        ::remove (hard.c_str ());
    }

    /**
     * @brief create the test file.
     */
    static void create ()
    {
        std::ofstream file (path);
        file << "abcdef";
    }

    /**
     * @brief read the content of the given file.
     * @param filepath path of the file to read.
     * @return file content.
     */
    static std::string content (const std::string& filepath)
    {
        std::ifstream file (filepath);
        return std::string (std::istreambuf_iterator<char> (file), std::istreambuf_iterator<char> ());
    }

protected:
    /// file base.
    static const std::string base;

    /// file name without extension.
    static const std::string stem;

    /// file extension.
    static const std::string ext;

    /// file name.
    static const std::string name;

    /// file path.
    static const std::string path;

    /// copy path.
    static const std::string copy;

    /// rename path.
    static const std::string other;

    /// symbolic link path.
    static const std::string sym;

    /// hard link path.
    static const std::string hard;
};

const std::string FileSystem::base = "/tmp/";
const std::string FileSystem::stem = "file_test";
const std::string FileSystem::ext = "txt";
const std::string FileSystem::name = stem + "." + ext;
const std::string FileSystem::path = base + name;
const std::string FileSystem::copy = base + stem + ".copy";
const std::string FileSystem::other = base + stem + ".other";
const std::string FileSystem::sym = base + stem + ".sym";
const std::string FileSystem::hard = base + stem + ".hard";

/**
 * @brief Test base method.
 */
TEST_F (FileSystem, base)
{
    ASSERT_EQ (join::base ("foo"), "");
    ASSERT_EQ (join::base ("foo/bar"), "foo/");
    ASSERT_EQ (join::base ("foo/bar/"), "foo/bar/");
    ASSERT_EQ (join::base ("foo/bar/somefile.txt"), "foo/bar/");
    ASSERT_EQ (join::base ("/foo/bar"), "/foo/");
    ASSERT_EQ (join::base ("/foo/bar/"), "/foo/bar/");
    ASSERT_EQ (join::base ("/foo/bar/somefile.txt"), "/foo/bar/");
}

/**
 * @brief Test filename method.
 */
TEST_F (FileSystem, filename)
{
    ASSERT_EQ (join::filename ("bar"), "bar");
    ASSERT_EQ (join::filename ("foo/bar"), "bar");
    ASSERT_EQ (join::filename ("foo/bar/"), "");
    ASSERT_EQ (join::filename ("foo/bar/somefile.txt"), "somefile.txt");
    ASSERT_EQ (join::filename ("/foo/bar"), "bar");
    ASSERT_EQ (join::filename ("/foo/bar/"), "");
    ASSERT_EQ (join::filename ("/foo/bar/somefile.txt"), "somefile.txt");
}

/**
 * @brief Test extension method.
 */
TEST_F (FileSystem, extension)
{
    ASSERT_EQ (join::extension ("foo/bar"), "");
    ASSERT_EQ (join::extension ("foo/bar/"), "");
    ASSERT_EQ (join::extension ("foo/bar/somefile.txt"), "txt");
    ASSERT_EQ (join::extension ("/foo/bar"), "");
    ASSERT_EQ (join::extension ("/foo/bar/"), "");
    ASSERT_EQ (join::extension ("/foo/bar/somefile.txt"), "txt");
}

/**
 * @brief Test mime method.
 */
TEST_F (FileSystem, mime)
{
    ASSERT_EQ (join::mime ("foo.htm"), "text/html");
    ASSERT_EQ (join::mime ("foo.html"), "text/html");
    ASSERT_EQ (join::mime ("foo.css"), "text/css");
    ASSERT_EQ (join::mime ("foo.less"), "text/css");
    ASSERT_EQ (join::mime ("foo.js"), "application/javascript");
    ASSERT_EQ (join::mime ("foo.xml"), "text/xml");
    ASSERT_EQ (join::mime ("foo.json"), "application/json");
    ASSERT_EQ (join::mime ("foo.txt"), "text/plain");
    ASSERT_EQ (join::mime ("foo.properties"), "text/x-java-properties");
    ASSERT_EQ (join::mime ("foo.jpg"), "image/jpeg");
    ASSERT_EQ (join::mime ("foo.jpeg"), "image/jpeg");
    ASSERT_EQ (join::mime ("foo.png"), "image/png");
    ASSERT_EQ (join::mime ("foo.bmp"), "image/bmp");
    ASSERT_EQ (join::mime ("foo.gif"), "image/gif");
    ASSERT_EQ (join::mime ("foo.jpe"), "image/jpg");
    ASSERT_EQ (join::mime ("foo.xbm"), "image/xbm");
    ASSERT_EQ (join::mime ("foo.tiff"), "image/tiff");
    ASSERT_EQ (join::mime ("foo.tif"), "image/tiff");
    ASSERT_EQ (join::mime ("foo.ico"), "image/x-icon");
    ASSERT_EQ (join::mime ("foo.svg"), "image/svg+xml");
    ASSERT_EQ (join::mime ("foo.pdf"), "application/pdf");
    ASSERT_EQ (join::mime ("foo.mp3"), "audio/mpeg");
    ASSERT_EQ (join::mime ("foo.mp4"), "audio/mp4");
    ASSERT_EQ (join::mime ("foo.zip"), "application/zip");
    ASSERT_EQ (join::mime ("foo.bz2"), "application/x-bzip");
    ASSERT_EQ (join::mime ("foo.tbz2"), "application/x-bzip");
    ASSERT_EQ (join::mime ("foo.tb2"), "application/x-bzip");
    ASSERT_EQ (join::mime ("foo.gz"), "application/x-gzip");
    ASSERT_EQ (join::mime ("foo.gzip"), "application/x-gzip");
    ASSERT_EQ (join::mime ("foo.tar"), "application/x-tar");
    ASSERT_EQ (join::mime ("foo.rar"), "application/x-rar-compressed");
    ASSERT_EQ (join::mime ("foo.tpl"), "application/vnd.groove-tool-template");
    ASSERT_EQ (join::mime ("foo.woff"), "application/font-woff");
    ASSERT_EQ (join::mime ("foo.woff2"), "application/font-woff2");
    ASSERT_EQ (join::mime ("foo.foo"), "application/octet-stream");
}

/**
 * @brief Test exists method.
 */
TEST_F (FileSystem, exists)
{
    ASSERT_FALSE (join::exists (path));

    std::ofstream file (path);
    ASSERT_TRUE (file.is_open ());
    ASSERT_TRUE (join::exists (path));

    file.close ();
    ASSERT_TRUE (join::exists (path));

    ::remove (path.c_str ());
    ASSERT_FALSE (join::exists (path));
}

/**
 * @brief Test readable method.
 */
TEST_F (FileSystem, readable)
{
    ASSERT_FALSE (join::readable (path));

    create ();
    ASSERT_TRUE (join::readable (path));

    ::remove (path.c_str ());
}

/**
 * @brief Test writable method.
 */
TEST_F (FileSystem, writable)
{
    ASSERT_FALSE (join::writable (path));

    create ();
    ASSERT_TRUE (join::writable (path));

    ::remove (path.c_str ());
}

/**
 * @brief Test executable method.
 */
TEST_F (FileSystem, executable)
{
    ASSERT_FALSE (join::executable (path));

    create ();
    ASSERT_FALSE (join::executable (path));

    ASSERT_EQ (::chmod (path.c_str (), 0755), 0);
    ASSERT_TRUE (join::executable (path));

    ::remove (path.c_str ());
}

/**
 * @brief Test size method.
 */
TEST_F (FileSystem, size)
{
    ASSERT_EQ (join::size (path), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_EQ (join::size (path), 6);

    ::remove (path.c_str ());
}

/**
 * @brief Test accessTime method.
 */
TEST_F (FileSystem, accessTime)
{
    ASSERT_EQ (join::accessTime (path), std::chrono::system_clock::time_point ());
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_GT (join::accessTime (path), std::chrono::system_clock::time_point ());

    ::remove (path.c_str ());
}

/**
 * @brief Test modifTime method.
 */
TEST_F (FileSystem, modifTime)
{
    ASSERT_EQ (join::modifTime (path), std::chrono::system_clock::time_point ());
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_GT (join::modifTime (path), std::chrono::system_clock::time_point ());

    ::remove (path.c_str ());
}

/**
 * @brief Test copy method.
 */
TEST_F (FileSystem, copy)
{
    ASSERT_EQ (join::copy (path, copy), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_EQ (join::copy (path, copy), 0) << join::lastError.message ();
    ASSERT_EQ (content (copy), "abcdef");

    ASSERT_EQ (join::copy (path, "/nonexistent/file_test.copy"), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    ASSERT_EQ (join::copy (path, "/dev/full"), -1);
    ASSERT_EQ (join::lastError, std::errc::invalid_argument);

    ::remove (copy.c_str ());
    ::remove (path.c_str ());
}

/**
 * @brief Test rename method.
 */
TEST_F (FileSystem, rename)
{
    ASSERT_EQ (join::rename (path, other), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_EQ (join::rename (path, other), 0) << join::lastError.message ();
    ASSERT_FALSE (join::exists (path));
    ASSERT_TRUE (join::exists (other));

    ::remove (other.c_str ());
}

/**
 * @brief Test remove method.
 */
TEST_F (FileSystem, remove)
{
    ASSERT_EQ (join::remove (path), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_EQ (join::remove (path), 0) << join::lastError.message ();
    ASSERT_FALSE (join::exists (path));
}

/**
 * @brief Test symlink method.
 */
TEST_F (FileSystem, symlink)
{
    create ();
    ASSERT_EQ (join::symlink (path, sym), 0) << join::lastError.message ();
    ASSERT_EQ (content (sym), "abcdef");

    ASSERT_EQ (join::symlink (path, sym), -1);
    ASSERT_EQ (join::lastError, std::errc::file_exists);

    ::remove (sym.c_str ());
    ::remove (path.c_str ());
}

/**
 * @brief Test hardlink method.
 */
TEST_F (FileSystem, hardlink)
{
    ASSERT_EQ (join::hardlink (path, hard), -1);
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_EQ (join::hardlink (path, hard), 0) << join::lastError.message ();
    ASSERT_EQ (content (hard), "abcdef");

    ::remove (hard.c_str ());
    ::remove (path.c_str ());
}

/**
 * @brief Test canonicalize method.
 */
TEST_F (FileSystem, canonicalize)
{
    ASSERT_TRUE (join::canonicalize (path).empty ());
    ASSERT_EQ (join::lastError, std::errc::no_such_file_or_directory);

    create ();
    ASSERT_EQ (join::symlink (path, sym), 0) << join::lastError.message ();
    ASSERT_EQ (join::canonicalize (sym), join::canonicalize (path));
    ASSERT_EQ (join::canonicalize (base + "../" + base + name), join::canonicalize (path));

    ::remove (sym.c_str ());
    ::remove (path.c_str ());
}

/**
 * @brief Test normalize method.
 */
TEST_F (FileSystem, normalize)
{
    ASSERT_EQ (join::normalize ("/../a/b/../c/./d.html"), "/a/c/d.html");
    ASSERT_EQ (join::normalize ("//a//b//c"), "/a/b/c");
    ASSERT_EQ (join::normalize ("../a/b"), "a/b");
    ASSERT_EQ (join::normalize ("./a/b"), "a/b");
    ASSERT_EQ (join::normalize ("/a/b/."), "/a/b/");
    ASSERT_EQ (join::normalize ("/a/b/.."), "/a/");
    ASSERT_EQ (join::normalize ("a/.."), "/");
    ASSERT_EQ (join::normalize ("."), "");
    ASSERT_EQ (join::normalize (".."), "");
    ASSERT_EQ (join::normalize ("mid/content=5/../6"), "mid/6");
}

/**
 * @brief main function.
 */
int main (int argc, char** argv)
{
    testing::InitGoogleTest (&argc, argv);
    return RUN_ALL_TESTS ();
}
