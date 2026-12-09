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
#include <join/io_operation.hpp>
#include <join/proactor.hpp>

using join::IoOperation;
using join::IoDescriptor;
using join::CompletionHandler;

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : IoOperation
// =========================================================================
IoOperation::IoOperation (const IoOperation& other) noexcept
{
    code = other.code;
    state.store (other.state.load (std::memory_order_relaxed), std::memory_order_relaxed);
    resume = other.resume;
#ifdef JOIN_HAS_IO_URING
    index = other.index;
    result = other.result;
#else
    next = other.next;
#endif
    linked = other.linked;
    multishot = other.multishot;
    more = other.more;
    handler = other.handler;
    descriptor = other.descriptor;
    flags = other.flags;
    data = other.data;
    timer = other.timer;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : operator=
// =========================================================================
IoOperation& IoOperation::operator= (const IoOperation& other) noexcept
{
    code = other.code;
#ifdef JOIN_HAS_IO_URING
    index = other.index;
    result = other.result;
#else
    next = other.next;
#endif
    linked = other.linked;
    multishot = other.multishot;
    more = other.more;
    handler = other.handler;
    descriptor = other.descriptor;
    flags = other.flags;
    data = other.data;
    timer = other.timer;
    return *this;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makePoll
// =========================================================================
IoOperation IoOperation::makePoll (IoDescriptor& descriptor, uint32_t events, CompletionHandler* handler) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Poll);
    op.handler = handler;
    op.descriptor = &descriptor;
    op.data.poll.events = events;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makePollMulti
// =========================================================================
IoOperation IoOperation::makePollMulti (IoDescriptor& descriptor, uint32_t events, CompletionHandler* handler) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Poll);
    op.multishot = true;
    op.handler = handler;
    op.descriptor = &descriptor;
    op.data.poll.events = events;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeAccept
// =========================================================================
IoOperation IoOperation::makeAccept (IoDescriptor& descriptor, sockaddr* addr, socklen_t* addrlen, int flags,
                                     CompletionHandler* handler) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Accept);
    op.handler = handler;
    op.descriptor = &descriptor;
    op.data.accept.addr = addr;
    op.data.accept.addrlen = addrlen;
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeAcceptMulti
// =========================================================================
IoOperation IoOperation::makeAcceptMulti (IoDescriptor& descriptor, int flags, CompletionHandler* handler) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Accept);
    op.multishot = true;
    op.handler = handler;
    op.descriptor = &descriptor;
    op.data.accept.addr = nullptr;
    op.data.accept.addrlen = nullptr;
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeConnect
// =========================================================================
IoOperation IoOperation::makeConnect (IoDescriptor& descriptor, const sockaddr* addr, socklen_t addrlen,
                                      CompletionHandler* handler) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Connect);
    op.handler = handler;
    op.descriptor = &descriptor;
    op.data.connect.addr = addr;
    op.data.connect.addrlen = addrlen;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeRead
// =========================================================================
IoOperation IoOperation::makeRead (IoDescriptor& descriptor, void* buf, size_t len, CompletionHandler* handler,
                                   bool linked, int64_t offset) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Read);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.rw.buf = buf;
    op.data.rw.len = static_cast<uint32_t> (len);
    op.data.rw.offset = offset;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeWrite
// =========================================================================
IoOperation IoOperation::makeWrite (IoDescriptor& descriptor, const void* buf, size_t len, CompletionHandler* handler,
                                    bool linked, int64_t offset) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Write);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.rw.buf = const_cast<void*> (buf);
    op.data.rw.len = static_cast<uint32_t> (len);
    op.data.rw.offset = offset;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeFsync
// =========================================================================
IoOperation IoOperation::makeFsync (IoDescriptor& descriptor, bool dataOnly, CompletionHandler* handler,
                                    bool linked) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Fsync);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.flags = dataOnly;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeRecvmsg
// =========================================================================
IoOperation IoOperation::makeRecvmsg (IoDescriptor& descriptor, msghdr* msg, int flags, CompletionHandler* handler,
                                      bool linked) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::RecvMsg);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.msg.msg = msg;
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeRecvmsgMulti
// =========================================================================
IoOperation IoOperation::makeRecvmsgMulti (IoDescriptor& descriptor, uint16_t group, msghdr* msg, int flags,
                                           CompletionHandler* handler) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::RecvMsg);
    op.multishot = true;
    op.handler = handler;
    op.descriptor = &descriptor;
    op.data.msg.msg = msg;
    op.flags = flags;
    op.data.msg.namelen = static_cast<uint16_t> (msg->msg_namelen);
    op.data.msg.controllen = static_cast<uint16_t> (msg->msg_controllen);
    op.data.msg.group = group;
    op.data.msg.ring = nullptr;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeSendmsg
// =========================================================================
IoOperation IoOperation::makeSendmsg (IoDescriptor& descriptor, const msghdr* msg, int flags,
                                      CompletionHandler* handler, bool linked) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::SendMsg);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.msg.msg = const_cast<msghdr*> (msg);
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeSendmsgZc
// =========================================================================
IoOperation IoOperation::makeSendmsgZc (IoDescriptor& descriptor, const msghdr* msg, int flags,
                                        CompletionHandler* handler, bool linked) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::SendMsgZc);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.msg.msg = const_cast<msghdr*> (msg);
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeRecv
// =========================================================================
IoOperation IoOperation::makeRecv (IoDescriptor& descriptor, void* buf, size_t len, int flags,
                                   CompletionHandler* handler, bool linked) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Recv);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.stream.buf = buf;
    op.data.stream.len = static_cast<uint32_t> (len);
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeRecvMulti
// =========================================================================
IoOperation IoOperation::makeRecvMulti (IoDescriptor& descriptor, uint16_t group, int flags,
                                        CompletionHandler* handler) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Recv);
    op.multishot = true;
    op.handler = handler;
    op.descriptor = &descriptor;
    op.data.stream.buf = nullptr;
    op.data.stream.len = 0;
    op.data.stream.group = group;
    op.data.stream.ring = nullptr;
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeSend
// =========================================================================
IoOperation IoOperation::makeSend (IoDescriptor& descriptor, const void* buf, size_t len, int flags,
                                   CompletionHandler* handler, bool linked) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::Send);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.stream.buf = const_cast<void*> (buf);
    op.data.stream.len = static_cast<uint32_t> (len);
    op.flags = flags;
    return op;
}

// =========================================================================
//   CLASS     : IoOperation
//   METHOD    : makeSendZc
// =========================================================================
IoOperation IoOperation::makeSendZc (IoDescriptor& descriptor, const void* buf, size_t len, int flags,
                                     CompletionHandler* handler, bool linked) noexcept
{
    IoOperation op;
    op.code = static_cast<uint8_t> (IoOperation::Opcode::SendZc);
    op.handler = handler;
    op.linked = linked;
    op.descriptor = &descriptor;
    op.data.stream.buf = const_cast<void*> (buf);
    op.data.stream.len = static_cast<uint32_t> (len);
    op.flags = flags;
    return op;
}
