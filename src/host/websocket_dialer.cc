#include "host/websocket_dialer.h"

#include <utility>

namespace workerlet::host {

struct WebSocketDialer::Impl {
    std::shared_ptr<OutboundChannelDispatcher> owned_dispatcher;
    std::unique_ptr<OutboundChannelEndpoint> endpoint;

    Impl(EgressPolicy policy, protocol::ChannelLimits limits, std::function<bool(Command)> sender,
         std::function<void(size_t)> release, WebSocketDialerOptions options) {
        std::shared_ptr<OutboundChannelDispatcher> dispatcher = std::move(options.dispatcher);
        if (!dispatcher) {
            OutboundDispatcherOptions dispatcher_opts;
            dispatcher_opts.io_threads = 1;
            owned_dispatcher = OutboundChannelDispatcher::create(std::move(dispatcher_opts));
            dispatcher = owned_dispatcher;
        }
        OutboundEndpointOptions endpoint_opts;
        endpoint_opts.budget = std::move(options.budget);
        endpoint_opts.dns_servers = std::move(options.dns_servers);
        endpoint_opts.on_phase = std::move(options.on_phase);
        endpoint = dispatcher->open_worker_endpoint(std::move(policy), limits, std::move(sender),
                                                    std::move(release), std::move(endpoint_opts));
    }
};

WebSocketDialer::WebSocketDialer(EgressPolicy policy, protocol::ChannelLimits limits,
                                 std::function<bool(Command)> sender,
                                 std::function<void(size_t)> release,
                                 WebSocketDialerOptions options)
    : impl_(std::make_unique<Impl>(std::move(policy), limits, std::move(sender), std::move(release),
                                   std::move(options))) {}

WebSocketDialer::~WebSocketDialer() { stop_and_join(); }

void WebSocketDialer::post(WorkerEvent event) {
    if (impl_ && impl_->endpoint) {
        impl_->endpoint->post(std::move(event));
    }
}

void WebSocketDialer::request_stop() {
    if (impl_ && impl_->endpoint) {
        impl_->endpoint->request_stop();
    }
}

void WebSocketDialer::stop_and_join() {
    if (!impl_) {
        return;
    }
    if (impl_->endpoint) {
        impl_->endpoint->stop_and_join();
        impl_->endpoint.reset();
    }
    if (impl_->owned_dispatcher) {
        impl_->owned_dispatcher->stop_and_join();
        impl_->owned_dispatcher.reset();
    }
}

} // namespace workerlet::host
