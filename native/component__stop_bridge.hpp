#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// A stop token that fires when foobar2000's token does, for the span of one blocking wait.
class StopBridge {
public:
    explicit StopBridge(abort_callback& abort) : notify_(abort, [this] { source_.request_stop(); }) {}
    std::stop_token token() const { return source_.get_token(); }

private:
    std::stop_source source_;
    fb2k::abort_notify notify_;
};

// For its span, the listener's cancel closes the request, which ends a call blocked on it. One per request phase
// (waiting for headers, reading a body), never one per read.
class CloseOnAbort {
public:
    CloseOnAbort(abort_callback& abort, HttpHandle& request) : notify_(abort, [&request] { request.close_under_caller(); }) {}

private:
    fb2k::abort_notify notify_;
};
