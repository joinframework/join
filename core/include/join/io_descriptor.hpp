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

#ifndef JOIN_CORE_IO_DESCRIPTOR_HPP
#define JOIN_CORE_IO_DESCRIPTOR_HPP

// libjoin.
#include <join/io_operation.hpp>

// C.
#include <cstdint>
#include <poll.h>

namespace join
{
#ifndef JOIN_HAS_IO_URING
    // forward declaration.
    template <typename IoPolicy>
    class EpollIoBackend;

    /**
     * @brief I/O direction state of a descriptor.
     */
    class IoDirection final
    {
    public:
        /**
         * @brief get the first operation.
         * @return first operation, nullptr if none.
         */
        IoOperation* front () const noexcept
        {
            return _head;
        }

        /**
         * @brief append an operation.
         * @param op operation.
         */
        void push (IoOperation& op) noexcept
        {
            op.next = nullptr;

            if (_tail != nullptr)
            {
                _tail->next = &op;
            }
            else
            {
                _head = &op;
            }

            _tail = &op;
        }

        /**
         * @brief remove the first pending operation.
         */
        void pop () noexcept
        {
            _head = _head->next;

            if (_head == nullptr)
            {
                _tail = nullptr;
            }
        }

        /**
         * @brief remove an operation.
         * @param op operation.
         * @return true if found.
         */
        bool remove (IoOperation& op) noexcept
        {
            IoOperation* prev = nullptr;
            IoOperation* current = _head;

            while ((current != nullptr) && (current != &op))
            {
                prev = current;
                current = current->next;
            }

            if (current == nullptr)
            {
                return false;
            }

            if (prev != nullptr)
            {
                prev->next = op.next;
            }
            else
            {
                _head = op.next;
            }

            if (_tail == &op)
            {
                _tail = prev;
            }

            return true;
        }

        /**
         * @brief check if no operation is pending.
         * @return true if empty.
         */
        bool empty () const noexcept
        {
            return _head == nullptr;
        }

        /**
         * @brief check the direction readiness.
         * @return true if ready since the last EAGAIN.
         */
        bool ready () const noexcept
        {
            return _ready;
        }

        /**
         * @brief set the direction readiness.
         * @param ready true if ready.
         */
        void ready (bool ready) noexcept
        {
            _ready = ready;
        }

    private:
        /// first operation.
        IoOperation* _head = nullptr;

        /// last operation.
        IoOperation* _tail = nullptr;

        /// ready since the last EAGAIN.
        bool _ready = true;
    };

    /**
     * @brief I/O channel, the read and write directions of a descriptor.
     */
    class IoChannel final
    {
    public:
        /**
         * @brief get the read direction.
         * @return read direction.
         */
        IoDirection& read () noexcept
        {
            return _read;
        }

        /**
         * @brief get the write direction.
         * @return write direction.
         */
        IoDirection& write () noexcept
        {
            return _write;
        }

        /**
         * @brief get the direction of an operation.
         * @param op operation.
         * @return read or write direction.
         */
        IoDirection& direction (const IoOperation& op) noexcept
        {
            switch (op.code)
            {
                case IoOperation::Opcode::Poll:
                    if ((op.data.poll.events & POLLOUT) != 0)
                    {
                        return _write;
                    }
                    break;

                case IoOperation::Opcode::Connect:
                case IoOperation::Opcode::Write:
                case IoOperation::Opcode::SendMsg:
                case IoOperation::Opcode::SendMsgZc:
                case IoOperation::Opcode::Send:
                case IoOperation::Opcode::SendZc:
                    return _write;

                case IoOperation::Opcode::Accept:
                case IoOperation::Opcode::Read:
                case IoOperation::Opcode::Fsync:
                case IoOperation::Opcode::RecvMsg:
                case IoOperation::Opcode::Recv:
                    break;
            }

            return _read;
        }

        /**
         * @brief check if a direction can run, the reads waiting for a pending connection.
         * @param direction direction.
         * @return true if the direction can run.
         */
        bool runnable (const IoDirection& direction) const noexcept
        {
            return direction.ready () && ((&direction == &_write) || (_write.front () == nullptr) ||
                                          (_write.front ()->code != IoOperation::Opcode::Connect));
        }

        /**
         * @brief check if no operation is pending in any direction.
         * @return true if no operation is pending.
         */
        bool empty () const noexcept
        {
            return _read.empty () && _write.empty ();
        }

    private:
        /// read direction.
        IoDirection _read;

        /// write direction.
        IoDirection _write;
    };
#endif

    /**
     * @brief I/O descriptor, bound to the loop of its first operation until its handle is set again.
     */
    class IoDescriptor final
    {
    public:
        /**
         * @brief create instance.
         * @param fd non-blocking file descriptor, -1 if none.
         */
        explicit IoDescriptor (int fd = -1) noexcept
        : _handle (fd)
        {
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        IoDescriptor (const IoDescriptor& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        IoDescriptor& operator= (const IoDescriptor& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        IoDescriptor (IoDescriptor&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        IoDescriptor& operator= (IoDescriptor&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~IoDescriptor () = default;

        /**
         * @brief set the file descriptor.
         * @param fd non-blocking file descriptor, -1 if none.
         */
        void handle (int fd) noexcept
        {
            _handle = fd;
#ifndef JOIN_HAS_IO_URING
            _events = 0;
            _channel.read ().ready (true);
            _channel.write ().ready (true);
#endif
        }

        /**
         * @brief get the file descriptor.
         * @return file descriptor, -1 if none.
         */
        int handle () const noexcept
        {
            return _handle;
        }

    private:
#ifndef JOIN_HAS_IO_URING
        /**
         * @brief get the events registered with epoll.
         * @return registered events, 0 if not registered.
         */
        uint32_t events () const noexcept
        {
            return _events;
        }

        /**
         * @brief set the events registered with epoll.
         * @param events registered events, 0 if not registered.
         */
        void events (uint32_t events) noexcept
        {
            _events = events;
        }

        /**
         * @brief get the descriptor channel.
         * @return descriptor channel.
         */
        IoChannel& channel () noexcept
        {
            return _channel;
        }

        /**
         * @brief link descriptor to the pending descriptor list.
         * @param head first pending descriptor.
         */
        void link (IoDescriptor*& head) noexcept
        {
            _prev = nullptr;
            _next = head;

            if (head != nullptr)
            {
                head->_prev = this;
            }

            head = this;
        }

        /**
         * @brief unlink descriptor from the pending descriptor list.
         * @param head first pending descriptor.
         */
        void unlink (IoDescriptor*& head) noexcept
        {
            if (_prev != nullptr)
            {
                _prev->_next = _next;
            }
            else
            {
                head = _next;
            }

            if (_next != nullptr)
            {
                _next->_prev = _prev;
            }
        }
#endif

        /// file descriptor.
        int _handle = -1;

#ifndef JOIN_HAS_IO_URING
        /// events registered with epoll.
        uint32_t _events = 0;

        /// pending operations and readiness by direction.
        IoChannel _channel;

        /// previous pending descriptor.
        IoDescriptor* _prev = nullptr;

        /// next pending descriptor.
        IoDescriptor* _next = nullptr;

        /// friendship with epoll I/O backend.
        template <typename>
        friend class EpollIoBackend;
#endif
    };
}

#endif
