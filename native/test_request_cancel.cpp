#include "request_cancel.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>

int main() {
    using doujin::RequestCancel;
    using doujin::RequestStopScope;

    // Nobody asks to stop: the request is closed once, when its owner is done with it.
    {
        int closed = 0;
        {
            std::stop_source source;
            const RequestCancel owner(source.get_token(), [&] { ++closed; });
            assert(!owner.stopped() && closed == 0);
        }
        assert(closed == 1);
    }
    // A stop closes it at once, and the owner does not close it a second time.
    {
        int closed = 0;
        {
            std::stop_source source;
            const RequestCancel owner(source.get_token(), [&] { ++closed; });
            source.request_stop();
            assert(owner.stopped() && closed == 1);
        }
        assert(closed == 1);
    }
    // A stop asked for before the request existed closes it as it is made.
    {
        int closed = 0;
        std::stop_source source;
        source.request_stop();
        {
            const RequestCancel owner(source.get_token(), [&] { ++closed; });
            assert(owner.stopped() && closed == 1);
        }
        assert(closed == 1);
    }
    // A stop after the owner is done does nothing.
    {
        int closed = 0;
        std::stop_source source;
        { const RequestCancel owner(source.get_token(), [&] { ++closed; }); }
        source.request_stop();
        assert(closed == 1);
    }
    // A stop from another thread, racing the owner finishing: closed exactly once either way.
    for (int round = 0; round < 200; ++round) {
        std::atomic<int> closed{0};
        std::stop_source source;
        std::thread other([&] { source.request_stop(); });
        { const RequestCancel owner(source.get_token(), [&] { ++closed; }); }
        other.join();
        assert(closed == 1);
    }
    // The stop that applies to requests made on this thread, for the span of a job; none outside one.
    {
        assert(!doujin::request_stop().stop_possible());
        std::stop_source outer, inner;
        {
            const RequestStopScope job(outer.get_token());
            assert(doujin::request_stop() == outer.get_token());
            {
                const RequestStopScope nested(inner.get_token());
                assert(doujin::request_stop() == inner.get_token());
            }
            assert(doujin::request_stop() == outer.get_token());
            std::thread other([] { assert(!doujin::request_stop().stop_possible()); });
            other.join();
        }
        assert(!doujin::request_stop().stop_possible());
    }
}
