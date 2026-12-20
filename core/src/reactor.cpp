/**
 * MIT License
 *
 * Copyright (c) 2022 Mathieu Rabine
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
#include <join/backoff.hpp>
#include <join/reactor.hpp>

using join::Backoff;
using join::Reactor;
using join::ReactorThread;

template class join::BasicIoLoop<join::EpollBackend<join::IoDefaultPolicy>, join::EventVisitor>;

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : reactor
// =========================================================================
Reactor& ReactorThread::reactor ()
{
    return instance ()._reactor;
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : affinity
// =========================================================================
int ReactorThread::affinity (int core)
{
    return instance ()._dispatcher.affinity (core);
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : affinity
// =========================================================================
int ReactorThread::affinity ()
{
    return instance ()._dispatcher.affinity ();
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : priority
// =========================================================================
int ReactorThread::priority (int prio)
{
    return instance ()._dispatcher.priority (prio);
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : priority
// =========================================================================
int ReactorThread::priority ()
{
    return instance ()._dispatcher.priority ();
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : handle
// =========================================================================
pthread_t ReactorThread::handle ()
{
    return instance ()._dispatcher.handle ();
}

#ifdef JOIN_HAS_NUMA
// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : mbind
// =========================================================================
int ReactorThread::mbind (int numa)
{
    return instance ()._reactor.mbind (numa);
}
#endif

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : mlock
// =========================================================================
int ReactorThread::mlock ()
{
    return instance ()._reactor.mlock ();
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : instance
// =========================================================================
ReactorThread& ReactorThread::instance ()
{
    static ReactorThread reactorThread;
    return reactorThread;
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : ReactorThread
// =========================================================================
ReactorThread::ReactorThread ()
{
    _dispatcher = Thread ([this] () {
        _reactor.run ();
    });

    Backoff backoff;
    while (!_reactor.isRunning ())
    {
        backoff ();
    }
}

// =========================================================================
//   CLASS     : ReactorThread
//   METHOD    : ~ReactorThread
// =========================================================================
ReactorThread::~ReactorThread ()
{
    _reactor.stop ();
    _dispatcher.join ();
}
