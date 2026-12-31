#ifndef WORKERLET_HOST_WEBSOCKET_DIALER_H
#define WORKERLET_HOST_WEBSOCKET_DIALER_H

#include "common/egress_policy.h"
#include "host/outbound_channel_dispatcher.h"
#include "host/worker_executor.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace workerlet::host {

struct WebSocketDialerOptions {
    std::shared_ptr<ServiceChannelBudget> budget;
    // Optional shared dispatcher; when null, WebSocketDialer owns a private
    // 1-thread OutboundChannelDispatcher.
    std::shared_ptr<OutboundChannelDispatcher> dispatcher;
    // Native diagnostics/test configuration, never derived from worker
    // payloads. Empty DNS servers preserves system DNS configuration.
    std::string dns_servers;
    std::function<void(uint64_t, DialPhase)> on_phase;
};

// Thin compatibility facade over OutboundChannelDispatcher +
// OutboundChannelEndpoint.
class WebSocketDialer {
  public:
    WebSocketDialer(EgressPolicy authority, protocol::ChannelLimits limits,
                    std::function<bool(Command)> sender, std::function<void(size_t)> release,
                    WebSocketDialerOptions options = {});
    ~WebSocketDialer();
    void post(WorkerEvent event);
    void request_stop();
    void stop_and_join();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace workerlet::host

#endif
