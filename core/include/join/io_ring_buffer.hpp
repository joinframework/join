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

#ifndef JOIN_CORE_IO_RING_BUFFER_HPP
#define JOIN_CORE_IO_RING_BUFFER_HPP

// libjoin.
#include <join/slab_allocator.hpp>
#include <join/function.hpp>
#include <join/memory.hpp>
#include <join/utils.hpp>
#include <join/error.hpp>

// C++.
#include <unordered_map>
#include <atomic>

// Libraries.
#ifdef JOIN_HAS_IO_URING
#include <liburing.h>
#endif

namespace join
{
    /**
     * @brief pool of buffers provided to the I/O backend.
     */
    class IoRingBuffer
    {
    public:
#ifdef JOIN_HAS_IO_URING
        /**
         * @brief create instance.
         * @param ring io_uring instance to register with.
         */
        explicit IoRingBuffer (io_uring* ring) noexcept
        : _uring (ring)
        {
        }
#else
        /**
         * @brief create instance.
         */
        IoRingBuffer () noexcept = default;
#endif

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        IoRingBuffer (const IoRingBuffer& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return this.
         */
        IoRingBuffer& operator= (const IoRingBuffer& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~IoRingBuffer ()
        {
            unregisterBuffer ();
        }

        /**
         * @brief provide the arena buffers to the backend.
         * @param group buffer group id.
         * @param arena arena owning the buffers, reserved until unregistered, must outlive this object.
         * @return 0 on success, -1 on failure.
         * @throw std::system_error if the descriptor ring cannot be mapped.
         */
        template <size_t Count, size_t Size>
        int registerBuffer (uint16_t group, LocalMem::SlabAllocator<Count, Size>& arena)
        {
            static_assert (isPow2 (Count), "buffer count must be a power of two");

            if (JOIN_UNLIKELY (_base != nullptr))
            {
                lastError = make_error_code (Errc::InUse);
                return -1;
            }

#ifdef JOIN_HAS_IO_URING
            _mapping = LocalMem (Count * sizeof (io_uring_buf));
#endif

            if (JOIN_UNLIKELY (!arena.reserveAll ()))
            {
                lastError = make_error_code (Errc::InUse);
                return -1;
            }

#ifdef JOIN_HAS_IO_URING
            io_uring_buf_reg reg = {};
            reg.ring_addr = reinterpret_cast<uint64_t> (_mapping.get ());
            reg.ring_entries = Count;
            reg.bgid = group;

            int ret = io_uring_register_buf_ring (_uring, &reg, 0);
            if (JOIN_UNLIKELY (ret < 0))
            {
                arena.releaseAll ();
                _mapping = LocalMem ();
                lastError = std::error_code (-ret, std::system_category ());
                return -1;
            }

            _ring = static_cast<io_uring_buf_ring*> (_mapping.get ());
#endif

            _base = static_cast<char*> (arena.getPtr (0));
            _release = [&arena] () {
                arena.releaseAll ();
            };
            _size = Size;
            _count = Count;
            _group = group;

#ifdef JOIN_HAS_IO_URING
            io_uring_buf_ring_init (_ring);

            for (uint16_t bid = 0; bid < _count; ++bid)
            {
                io_uring_buf_ring_add (_ring, get (bid), _size, bid, static_cast<int> (_count - 1), bid);
            }

            io_uring_buf_ring_advance (_ring, static_cast<int> (_count));
#else
            _free = 0;

            for (uint16_t bid = 0; bid < _count - 1; ++bid)
            {
                *static_cast<uint16_t*> (get (bid)) = bid + 1;
            }

            *static_cast<uint16_t*> (get (_count - 1)) = _none;
#endif

            return 0;
        }

        /**
         * @brief withdraw the buffers and give them back to the arena.
         * @return 0 on success, -1 on failure.
         */
        int unregisterBuffer () noexcept
        {
            if (_base == nullptr)
            {
                return 0;
            }

#ifdef JOIN_HAS_IO_URING
            int ret = io_uring_unregister_buf_ring (_uring, _group);
            if (JOIN_UNLIKELY (ret < 0))
            {
                // LCOV_EXCL_START
                lastError = std::error_code (-ret, std::system_category ());
                return -1;
                // LCOV_EXCL_STOP
            }

            _mapping = LocalMem ();
            _ring = nullptr;
#else
            _free = _none;
#endif

            _release ();
            _release = nullptr;
            _base = nullptr;
            _size = 0;
            _count = 0;
            _group = 0;

            return 0;
        }

#ifndef JOIN_HAS_IO_URING
        /**
         * @brief take a free buffer.
         * @return buffer index, or -1 if none is available.
         */
        int select () noexcept
        {
            if (JOIN_UNLIKELY (_free == _none))
            {
                return -1;
            }

            uint16_t bid = _free;
            _free = *static_cast<uint16_t*> (get (bid));

            return bid;
        }
#endif

        /**
         * @brief give a buffer back.
         * @param bid buffer index.
         */
        void recycle (uint16_t bid) noexcept
        {
#ifdef JOIN_HAS_IO_URING
            io_uring_buf_ring_add (_ring, get (bid), _size, bid, static_cast<int> (_count - 1), 0);
            io_uring_buf_ring_advance (_ring, 1);
#else
            *static_cast<uint16_t*> (get (bid)) = _free;
            _free = bid;
#endif
        }

        /**
         * @brief bind an operation to this buffer ring.
         */
        void bind () noexcept
        {
            _armed.fetch_add (1, std::memory_order_relaxed);
        }

        /**
         * @brief unbind an operation from this buffer ring.
         */
        void unbind () noexcept
        {
            _armed.fetch_sub (1, std::memory_order_release);
        }

        /**
         * @brief check whether operations are still bound to this buffer ring.
         * @return true if at least one operation is bound.
         */
        bool armed () const noexcept
        {
            return _armed.load (std::memory_order_acquire) != 0;
        }

        /**
         * @brief get the address of a buffer.
         * @param bid buffer index.
         * @return pointer to the buffer.
         */
        void* get (uint16_t bid) const noexcept
        {
            return _base + (bid * _size);
        }

        /**
         * @brief get the buffer group id.
         * @return buffer group id.
         */
        uint16_t group () const noexcept
        {
            return _group;
        }

        /**
         * @brief get the size of a buffer.
         * @return size of a buffer in bytes.
         */
        uint32_t size () const noexcept
        {
            return _size;
        }

        /**
         * @brief get the number of buffers.
         * @return number of buffers.
         */
        uint16_t count () const noexcept
        {
            return _count;
        }

    private:
        /// no free buffer sentinel.
        static constexpr uint16_t _none = UINT16_MAX;

#ifdef JOIN_HAS_IO_URING
        /// io_uring instance.
        io_uring* _uring = nullptr;

        /// mapping owning the descriptor ring.
        LocalMem _mapping;

        /// descriptor ring shared with the kernel.
        io_uring_buf_ring* _ring = nullptr;
#else
        /// index of the first free buffer.
        uint16_t _free = _none;
#endif

        /// base address of the buffer area.
        char* _base = nullptr;

        /// give the buffers back to the arena.
        Function<void ()> _release;

        /// size of one buffer.
        uint32_t _size = 0;

        /// number of buffers.
        uint16_t _count = 0;

        /// buffer group id.
        uint16_t _group = 0;

        /// number of operations bound to this buffer ring.
        std::atomic<uint32_t> _armed{0};
    };

    /**
     * @brief provided buffer rings by group.
     */
    class IoRingBuffers
    {
    public:
#ifdef JOIN_HAS_IO_URING
        /**
         * @brief create instance.
         * @param ring io_uring instance to register with.
         */
        explicit IoRingBuffers (io_uring* ring) noexcept
        : _uring (ring)
        {
        }
#else
        /**
         * @brief create instance.
         */
        IoRingBuffers () noexcept = default;
#endif

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        IoRingBuffers (const IoRingBuffers& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return this.
         */
        IoRingBuffers& operator= (const IoRingBuffers& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~IoRingBuffers () = default;

        /**
         * @brief register a provided buffer ring.
         * @param group buffer group id.
         * @param arena arena owning the buffers, reserved until the ring is unregistered, must outlive the context.
         * @return 0 on success, -1 on failure.
         */
        template <size_t Count, size_t Size>
        int registerBuffer (uint16_t group, LocalMem::SlabAllocator<Count, Size>& arena)
        {
#ifdef JOIN_HAS_IO_URING
            auto [it, inserted] = _rings.try_emplace (group, _uring);
#else
            auto [it, inserted] = _rings.try_emplace (group);
#endif

            if (JOIN_UNLIKELY (!inserted))
            {
                lastError = make_error_code (Errc::InUse);
                return -1;
            }

            if (JOIN_UNLIKELY (it->second.registerBuffer (group, arena) == -1))
            {
                _rings.erase (it);
                return -1;
            }

            return 0;
        }

        /**
         * @brief register a provided buffer ring under the lowest free group id.
         * @param arena arena owning the buffers, reserved until the ring is unregistered, must outlive the context.
         * @return group id on success, -1 on failure.
         */
        template <size_t Count, size_t Size>
        int registerBuffer (LocalMem::SlabAllocator<Count, Size>& arena)
        {
            uint32_t group = 0;

            while ((group <= UINT16_MAX) && (_rings.count (static_cast<uint16_t> (group)) != 0))
            {
                ++group;
            }

            if (JOIN_UNLIKELY (group > UINT16_MAX))
            {
                // LCOV_EXCL_START
                lastError = make_error_code (Errc::OutOfMemory);
                return -1;
                // LCOV_EXCL_STOP
            }

            if (JOIN_UNLIKELY (registerBuffer (static_cast<uint16_t> (group), arena) == -1))
            {
                return -1;
            }

            return static_cast<int> (group);
        }

        /**
         * @brief unregister a provided buffer ring.
         * @param group buffer group id.
         * @return 0 on success, -1 on failure.
         */
        int unregisterBuffer (uint16_t group) noexcept
        {
            auto it = _rings.find (group);

            if (JOIN_UNLIKELY (it == _rings.end ()))
            {
                lastError = make_error_code (Errc::NotFound);
                return -1;
            }

            if (JOIN_UNLIKELY (it->second.armed ()))
            {
                lastError = make_error_code (Errc::InUse);
                return -1;
            }

            if (JOIN_UNLIKELY (it->second.unregisterBuffer () == -1))
            {
                return -1;  // LCOV_EXCL_LINE
            }

            _rings.erase (it);

            return 0;
        }

        /**
         * @brief find a provided buffer ring.
         * @param group buffer group id.
         * @return buffer ring, nullptr if none is registered under this group id.
         */
        IoRingBuffer* find (uint16_t group) noexcept
        {
            auto it = _rings.find (group);

            if (JOIN_UNLIKELY (it == _rings.end ()))
            {
                lastError = make_error_code (Errc::NotFound);
                return nullptr;
            }

            return &it->second;
        }

        /**
         * @brief unregister all the provided buffer rings.
         */
        void clear () noexcept
        {
            _rings.clear ();
        }

    private:
#ifdef JOIN_HAS_IO_URING
        /// io_uring instance.
        io_uring* _uring = nullptr;
#endif

        /// provided buffer rings by group.
        std::unordered_map<uint16_t, IoRingBuffer> _rings;
    };
}

#endif
