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


#ifndef JOIN_CORE_PROACTOR_HPP
#define JOIN_CORE_PROACTOR_HPP

// libjoin.
#include <join/io_operation.hpp>
#include <join/io_loop.hpp>
#include <join/utils.hpp>

#ifdef JOIN_HAS_IO_URING
#include <join/io_backend_uring_io.hpp>
#else
#include <join/io_backend_epoll_io.hpp>
#endif

// C.
#include <cerrno>

namespace join
{
    /**
     * @brief completion handler.
     */
    class CompletionHandler
    {
    public:
        /**
         * @brief create instance.
         */
        CompletionHandler () = default;

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        CompletionHandler (const CompletionHandler& other) = default;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        CompletionHandler& operator= (const CompletionHandler& other) = default;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        CompletionHandler (CompletionHandler&& other) = default;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        CompletionHandler& operator= (CompletionHandler&& other) = default;

        /**
         * @brief destroy instance.
         */
        virtual ~CompletionHandler () = default;

    protected:
        /**
         * @brief method called when an operation completes successfully.
         * @param op completed operation, left idle when a multishot ended and can be resubmitted.
         * @param result number of bytes transferred, operation-specific value, or negative errno on failure.
         */
        virtual void onComplete ([[maybe_unused]] IoOperation& op, [[maybe_unused]] int result)
        {
            // do nothing.
        }

        /**
         * @brief method called when an operation is cancelled.
         * @param op cancelled operation.
         * @param result -ECANCELED, or other negative errno on failure.
         */
        virtual void onCancel ([[maybe_unused]] IoOperation& op, [[maybe_unused]] int result)
        {
            // do nothing.
        }

        /// friendship with completion visitor.
        friend struct CompletionVisitor;
    };

    /**
     * @brief completion visitor, running the completion handlers of the proactor.
     */
    struct CompletionVisitor
    {
        /// handler type.
        using Handler = CompletionHandler;

        /**
         * @brief run the handler of a completed operation.
         * @param op operation.
         * @param result operation result.
         */
        static void visit (IoOperation& op, int result) noexcept
        {
            if (JOIN_UNLIKELY (op.handler == nullptr))
            {
                return;
            }

            if (result == -ECANCELED)
            {
                op.handler->onCancel (op, result);
                return;
            }

            op.handler->onComplete (op, result);
        }
    };

#ifdef JOIN_HAS_IO_URING
    /// proactor over io_uring.
    template <typename IoPolicy = IoDefaultPolicy>
    using BasicProactor = BasicIoLoop<UringIoBackend<IoPolicy>, CompletionVisitor>;
#else
    /// proactor over epoll, with an AIO fallback.
    template <typename IoPolicy = IoDefaultPolicy>
    using BasicProactor = BasicIoLoop<EpollIoBackend<IoPolicy>, CompletionVisitor>;
#endif

    /// default proactor.
    using Proactor = BasicProactor<IoDefaultPolicy>;

    /**
     * @brief convenience class that owns a proactor running on a dedicated background thread.
     */
    template <typename IoPolicy>
    class BasicProactorThread
    {
    public:
        /**
         * @brief get the proactor instance owned by the singleton.
         * @return reference to the proactor.
         */
        static BasicProactor<IoPolicy>& proactor ()
        {
            return instance ()._proactor;
        }

        /**
         * @brief set proactor thread affinity.
         * @param core CPU core (-1 to disable pinning).
         * @return 0 on success, -1 on failure.
         */
        static int affinity (int core)
        {
            return instance ()._dispatcher.affinity (core);
        }

        /**
         * @brief get proactor thread affinity.
         * @return core index, or -1 if not pinned.
         */
        static int affinity () noexcept
        {
            return instance ()._dispatcher.affinity ();
        }

        /**
         * @brief set proactor thread scheduling priority.
         * @param prio 0 = SCHED_OTHER, 1-99 = SCHED_FIFO.
         * @return 0 on success, -1 on failure.
         */
        static int priority (int prio)
        {
            return instance ()._dispatcher.priority (prio);
        }

        /**
         * @brief get proactor thread scheduling priority.
         * @return current priority.
         */
        static int priority () noexcept
        {
            return instance ()._dispatcher.priority ();
        }

        /**
         * @brief get the native handle of the proactor thread.
         * @return pthread_t handle.
         */
        static pthread_t handle () noexcept
        {
            return instance ()._dispatcher.handle ();
        }

#ifdef JOIN_HAS_NUMA
        /**
         * @brief bind proactor command queue memory to a NUMA node.
         * @param numa NUMA node ID.
         * @return 0 on success, -1 on failure.
         */
        static int mbind (int numa) noexcept
        {
            return instance ()._proactor.mbind (numa);
        }
#endif

        /**
         * @brief lock proactor command queue memory in RAM.
         * @return 0 on success, -1 on failure.
         */
        static int mlock () noexcept
        {
            return instance ()._proactor.mlock ();
        }

    private:
        /**
         * @brief get the singleton instance.
         * @return reference to the singleton.
         */
        static BasicProactorThread& instance ()
        {
            static BasicProactorThread proactorThread;
            return proactorThread;
        }

        /**
         * @brief create instance and start the event loop thread.
         */
        BasicProactorThread ()
        {
            _dispatcher = Thread ([this] () {
                _proactor.run ();
            });

            Backoff backoff;
            while (!_proactor.isRunning ())
            {
                backoff ();
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        BasicProactorThread (const BasicProactorThread& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        BasicProactorThread& operator= (const BasicProactorThread& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        BasicProactorThread (BasicProactorThread&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        BasicProactorThread& operator= (BasicProactorThread&& other) = delete;

        /**
         * @brief destroy instance and stop the event loop thread.
         */
        ~BasicProactorThread ()
        {
            _proactor.stop ();
            _dispatcher.join ();
        }

        /// owned proactor instance.
        BasicProactor<IoPolicy> _proactor;

        /// background dispatcher thread.
        Thread _dispatcher;
    };

    /// default proactor thread.
    using ProactorThread = BasicProactorThread<IoDefaultPolicy>;
}

#endif
