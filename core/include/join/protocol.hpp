/**
 * MIT License
 *
 * Copyright (c) 2021 Mathieu Rabine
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

#ifndef JOIN_CORE_PROTOCOL_HPP
#define JOIN_CORE_PROTOCOL_HPP

// libjoin.
#include <join/endpoint.hpp>
#include <join/memory.hpp>

// C++.
#include <bit>

// C.
#include <net/ethernet.h>
#ifdef JOIN_HAS_XDP
#include <linux/if_xdp.h>
#endif
#include <cstddef>

namespace join
{
    template <class Protocol>
    class BasicSocket;

    template <class Protocol>
    class BasicRawSocket;

    template <class Protocol>
    class BasicDatagramSocket;

    template <class Protocol>
    class BasicStreamSocket;

    template <class Protocol>
    class BasicStreamAcceptor;

    template <class Protocol>
    class BasicSocketStream;

    struct IoDefaultPolicy;
    struct CompletionVisitor;

    template <typename Backend, typename Visitor>
    class BasicIoLoop;

#ifdef JOIN_HAS_IO_URING
    template <typename IoPolicy>
    class UringIoBackend;

    template <class Protocol, class ProactorType = BasicIoLoop<UringIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<UringIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncRawSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<UringIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncDatagramSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<UringIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncStreamSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<UringIoBackend<IoDefaultPolicy>, CompletionVisitor>>
    class BasicAsyncStreamAcceptor;
#else
    template <typename IoPolicy>
    class EpollIoBackend;

    template <class Protocol, class ProactorType = BasicIoLoop<EpollIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<EpollIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncRawSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<EpollIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncDatagramSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<EpollIoBackend<IoDefaultPolicy>, CompletionVisitor>,
              class Allocator = typename Protocol::AsyncAllocator>
    class BasicAsyncStreamSocket;

    template <class Protocol, class ProactorType = BasicIoLoop<EpollIoBackend<IoDefaultPolicy>, CompletionVisitor>>
    class BasicAsyncStreamAcceptor;
#endif

    /**
     * @brief RAW protocol class.
     */
    class Raw
    {
    public:
        using Endpoint = BasicLinkLayerEndpoint<Raw>;
        using Socket = BasicRawSocket<Raw>;
        using AsyncAllocator = LocalMem::SlabAllocator<16, 256>;
        using AsyncSocket = BasicAsyncRawSocket<Raw>;

        /**
         * @brief default constructor.
         */
        constexpr Raw () noexcept = default;

        /**
         * @brief get the protocol ip address family.
         * @return the protocol ip address family.
         */
        constexpr int family () const noexcept
        {
            return AF_PACKET;
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        constexpr int type () const noexcept
        {
            return SOCK_RAW;
        }

        /**
         * @brief get the protocol type.
         * @return the protocol type.
         */
        constexpr int protocol () const noexcept
        {
            if constexpr (std::endian::native == std::endian::little)
            {
                return (ETH_P_ALL >> 8) | (ETH_P_ALL << 8);
            }
            return ETH_P_ALL;
        }
    };

#ifdef JOIN_HAS_XDP
    /**
     * @brief XDP protocol class.
     */
    class Xdp
    {
    public:
        using Endpoint = BasicXdpEndpoint<Xdp>;

        /**
         * @brief default constructor.
         */
        constexpr Xdp () noexcept = default;

        /**
         * @brief get the protocol address family.
         * @return the protocol address family.
         */
        constexpr int family () const noexcept
        {
            return AF_XDP;
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        constexpr int type () const noexcept
        {
            return SOCK_RAW;
        }

        /**
         * @brief get the protocol type.
         * @return the protocol type.
         */
        constexpr int protocol () const noexcept
        {
            return 0;
        }
    };
#endif

    /**
     * @brief unix datagram protocol class.
     */
    class UnixDgram
    {
    public:
        using Endpoint = BasicUnixEndpoint<UnixDgram>;
        using Socket = BasicDatagramSocket<UnixDgram>;
        using AsyncAllocator = LocalMem::SlabAllocator<16, 256>;
        using AsyncSocket = BasicAsyncDatagramSocket<UnixDgram>;

        /**
         * @brief construct the unix datagram protocol instance by default.
         */
        constexpr UnixDgram () noexcept = default;

        /**
         * @brief get the protocol ip address family.
         * @return the protocol ip address family.
         */
        constexpr int family () const noexcept
        {
            return AF_UNIX;
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        constexpr int type () const noexcept
        {
            return SOCK_DGRAM;
        }

        /**
         * @brief get the protocol type.
         * @return the protocol type.
         */
        constexpr int protocol () const noexcept
        {
            return 0;
        }
    };

    /**
     * @brief unix stream protocol class.
     */
    class UnixStream
    {
    public:
        using Endpoint = BasicUnixEndpoint<UnixStream>;
        using Socket = BasicStreamSocket<UnixStream>;
        using Stream = BasicSocketStream<UnixStream>;
        using Acceptor = BasicStreamAcceptor<UnixStream>;
        using AsyncAllocator = LocalMem::SlabAllocator<16, 256>;
        using AsyncSocket = BasicAsyncStreamSocket<UnixStream>;
        using AsyncAcceptor = BasicAsyncStreamAcceptor<UnixStream>;

        /**
         * @brief construct the unix stream protocol instance by default.
         */
        constexpr UnixStream () noexcept = default;

        /**
         * @brief get the protocol ip address family.
         * @return the protocol ip address family.
         */
        constexpr int family () const noexcept
        {
            return AF_UNIX;
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        constexpr int type () const noexcept
        {
            return SOCK_STREAM;
        }

        /**
         * @brief get the protocol type.
         * @return the protocol type.
         */
        constexpr int protocol () const noexcept
        {
            return 0;
        }
    };

    /**
     * @brief UDP protocol class.
     */
    class Udp
    {
    public:
        using Endpoint = BasicInternetEndpoint<Udp>;
        using Socket = BasicDatagramSocket<Udp>;
        using AsyncAllocator = LocalMem::SlabAllocator<16, 256>;
        using AsyncSocket = BasicAsyncDatagramSocket<Udp>;

        /**
         * @brief construct the udp protocol instance.
         * @param family IP address family.
         */
        constexpr explicit Udp (int family = AF_INET) noexcept
        : _family (family)
        {
        }

        /**
         * @brief get protocol suitable for IPv4 address family.
         * @return an IPv4 address family suitable protocol.
         */
        static inline Udp& v4 () noexcept
        {
            static Udp udpv4 (AF_INET);
            return udpv4;
        }

        /**
         * @brief get protocol suitable for IPv6 address family.
         * @return an IPv6 address family suitable protocol.
         */
        static inline Udp& v6 () noexcept
        {
            static Udp udpv6 (AF_INET6);
            return udpv6;
        }

        /**
         * @brief get the protocol IP address family.
         * @return the protocol IP address family.
         */
        constexpr int family () const noexcept
        {
            return _family;
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        constexpr int type () const noexcept
        {
            return SOCK_DGRAM;
        }

        /**
         * @brief get the protocol type.
         * @return the protocol type.
         */
        constexpr int protocol () const noexcept
        {
            return IPPROTO_UDP;
        }

    private:
        /// IP address family.
        int _family;
    };

    /**
     * @brief check if equals.
     * @param a protocol to check.
     * @param b protocol to check.
     * @return true if equals.
     */
    constexpr bool operator== (const Udp& a, const Udp& b) noexcept
    {
        return a.family () == b.family ();
    }

    /**
     * @brief ICMP protocol class.
     */
    class Icmp
    {
    public:
        using Endpoint = BasicInternetEndpoint<Icmp>;
        using Socket = BasicDatagramSocket<Icmp>;
        using AsyncAllocator = LocalMem::SlabAllocator<16, 256>;
        using AsyncSocket = BasicAsyncDatagramSocket<Icmp>;

        /**
         * @brief create the icmp protocol instance.
         * @param family IP address family.
         */
        constexpr explicit Icmp (int family = AF_INET) noexcept
        : _family (family)
        {
        }

        /**
         * @brief get protocol suitable for IPv4 address family.
         * @return an IPv4 address family suitable protocol.
         */
        static inline Icmp& v4 () noexcept
        {
            static Icmp icmpv4 (AF_INET);
            return icmpv4;
        }

        /**
         * @brief get protocol suitable for IPv6 address family.
         * @return an IPv6 address family suitable protocol.
         */
        static inline Icmp& v6 () noexcept
        {
            static Icmp icmpv6 (AF_INET6);
            return icmpv6;
        }

        /**
         * @brief get the protocol IP address family.
         * @return the protocol IP address family.
         */
        constexpr int family () const noexcept
        {
            return _family;
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        constexpr int type () const noexcept
        {
            return SOCK_RAW;
        }

        /**
         * @brief get the protocol type.
         * @return the protocol type.
         */
        constexpr int protocol () const noexcept
        {
            if (family () == AF_INET6)
            {
                return int (IPPROTO_ICMPV6);
            }

            return IPPROTO_ICMP;
        }

    private:
        /// IP address family.
        int _family;
    };

    /**
     * @brief check if equal.
     * @param a protocol to compare.
     * @param b protocol to compare to.
     * @return true if equal.
     */
    constexpr bool operator== (const Icmp& a, const Icmp& b) noexcept
    {
        return a.family () == b.family ();
    }

    /**
     * @brief TCP protocol class.
     */
    class Tcp
    {
    public:
        using Endpoint = BasicInternetEndpoint<Tcp>;
        using Socket = BasicStreamSocket<Tcp>;
        using Stream = BasicSocketStream<Tcp>;
        using Acceptor = BasicStreamAcceptor<Tcp>;
        using AsyncAllocator = LocalMem::SlabAllocator<16, 256>;
        using AsyncSocket = BasicAsyncStreamSocket<Tcp>;
        using AsyncAcceptor = BasicAsyncStreamAcceptor<Tcp>;

        /**
         * @brief create the tcp protocol  instance.
         * @param family IP address family.
         */
        constexpr explicit Tcp (int family = AF_INET) noexcept
        : _family (family)
        {
        }

        /**
         * @brief get protocol suitable for IPv4 address family.
         * @return an IPv4 address family suitable protocol.
         */
        static inline Tcp& v4 () noexcept
        {
            static Tcp tcpv4 (AF_INET);
            return tcpv4;
        }

        /**
         * @brief get protocol suitable for IPv6 address family.
         * @return an IPv6 address family suitable protocol.
         */
        static inline Tcp& v6 () noexcept
        {
            static Tcp tcpv6 (AF_INET6);
            return tcpv6;
        }

        /**
         * @brief get the protocol IP address family.
         * @return the protocol IP address family.
         */
        constexpr int family () const noexcept
        {
            return _family;
        }

        /**
         * @brief get the protocol communication semantic.
         * @return the protocol communication semantic.
         */
        constexpr int type () const noexcept
        {
            return SOCK_STREAM;
        }

        /**
         * @brief get the protocol type.
         * @return the protocol type.
         */
        constexpr int protocol () const noexcept
        {
            return IPPROTO_TCP;
        }

    private:
        /// IP address family.
        int _family;
    };

    /**
     * @brief check if equals.
     * @param a protocol to check.
     * @param b protocol to check.
     * @return true if equals.
     */
    constexpr bool operator== (const Tcp& a, const Tcp& b) noexcept
    {
        return a.family () == b.family ();
    }
}

#endif
