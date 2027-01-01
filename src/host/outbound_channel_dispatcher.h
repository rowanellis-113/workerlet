#ifndef WORKERLET_HOST_OUTBOUND_CHANNEL_DISPATCHER_H
#define WORKERLET_HOST_OUTBOUND_CHANNEL_DISPATCHER_H

#include "common/egress_policy.h"
#include "host/worker_executor.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

typedef struct ssl_ctx_st SSL_CTX;

namespace workerlet::host {

struct TlsTrustStoreResult {
    bool ok = false;
    bool used_env_override = false;
    std::size_t certs_loaded = 0;
};

// Configures OpenSSL system root CA certificates (or honors explicit
// SSL_CERT_FILE / SSL_CERT_DIR overrides) on a client SSL_CTX.
TlsTrustStoreResult configure_tls_trust_store(SSL_CTX* ctx);

enum class DialPhase { kDns, kTcp, kTls, kHandshake, kProvisional, kOpen, kStopped };

// Immutable, thread-safe TLS client context initialized once per Host and
// shared across all worker outbound endpoints.
class SharedTlsContext {
  public:
    struct Impl;

    static std::shared_ptr<SharedTlsContext> create_default();
    static std::shared_ptr<SharedTlsContext> create_with_ca_bundle(const std::string& ca_file,
                                                                   const std::string& ca_dir = {});

    ~SharedTlsContext();
    SharedTlsContext(const SharedTlsContext&) = delete;
    SharedTlsContext& operator=(const SharedTlsContext&) = delete;

    bool ready() const noexcept;
    SSL_CTX* native_handle() const noexcept;
    const Impl& impl() const noexcept { return *impl_; }
    Impl& impl() noexcept { return *impl_; }

  private:
    explicit SharedTlsContext(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Extension seam for additional outbound channel kinds (e.g. v0.8.0
// kChannelKindCiepHttp = 3) dispatched on a worker endpoint's strand.
struct OutboundEndpointContext {
    std::function<void(Command)> send_command;
    const EgressPolicy* authority = nullptr;
    protocol::ChannelLimits limits;
    std::shared_ptr<ServiceChannelBudget> budget;
    std::string dns_servers;
    std::function<void(uint64_t, DialPhase)> on_phase;
    std::shared_ptr<SharedTlsContext> tls_context;
};

class OutboundChannelHandler {
  public:
    virtual ~OutboundChannelHandler() = default;
    virtual void on_event(WorkerEvent event) = 0;
    virtual void stop() = 0;
};

using OutboundKindHandler =
    std::function<std::unique_ptr<OutboundChannelHandler>(const OutboundEndpointContext&)>;

struct OutboundDispatcherOptions {
    // 0 selects clamp(hardware_concurrency(), 1, 4).
    std::size_t io_threads = 0;
    // Optional pre-built TLS context; created lazily on first endpoint open if null.
    std::shared_ptr<SharedTlsContext> tls_context;
};

struct OutboundEndpointOptions {
    std::shared_ptr<ServiceChannelBudget> budget;
    // Native diagnostics/test configuration, never derived from worker
    // payloads. Empty DNS servers preserves system DNS configuration.
    std::string dns_servers;
    std::function<void(uint64_t, DialPhase)> on_phase;
};

// Per-worker strand-serialized outbound channel owner backed by a shared
// OutboundChannelDispatcher. stop_and_join() tears down only this worker's
// dials/sessions on its strand and clears sender/release callbacks before
// returning, without stopping sibling endpoints or the shared I/O pool.
class OutboundChannelEndpoint {
  public:
    struct State;

    explicit OutboundChannelEndpoint(std::shared_ptr<State> state,
                                     std::function<void(size_t)> stopped_release = {});
    ~OutboundChannelEndpoint();
    OutboundChannelEndpoint(const OutboundChannelEndpoint&) = delete;
    OutboundChannelEndpoint& operator=(const OutboundChannelEndpoint&) = delete;

    void post(WorkerEvent event);
    void request_stop();
    void stop_and_join();

  private:
    std::shared_ptr<State> state_;
    std::function<void(size_t)> stopped_release_;
};

// Process/Host-shared outbound channel I/O pool. Starts lazily on the first
// open_worker_endpoint() so pure-HTTP hosts allocate zero threads, zero event
// loop descriptors, and zero SSL_CTX memory.
class OutboundChannelDispatcher : public std::enable_shared_from_this<OutboundChannelDispatcher> {
  public:
    struct Impl;

    static std::shared_ptr<OutboundChannelDispatcher>
    create(OutboundDispatcherOptions options = {});

    ~OutboundChannelDispatcher();
    OutboundChannelDispatcher(const OutboundChannelDispatcher&) = delete;
    OutboundChannelDispatcher& operator=(const OutboundChannelDispatcher&) = delete;

    void register_kind_handler(std::uint8_t channel_kind, OutboundKindHandler handler);

    std::unique_ptr<OutboundChannelEndpoint>
    open_worker_endpoint(EgressPolicy authority, protocol::ChannelLimits limits,
                         std::function<bool(Command)> sender, std::function<void(size_t)> release,
                         OutboundEndpointOptions options = {});

    void stop_and_join();

    bool is_started() const noexcept;
    std::size_t io_thread_count() const noexcept;
    std::shared_ptr<SharedTlsContext> shared_tls_context() const;

  private:
    explicit OutboundChannelDispatcher(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};

} // namespace workerlet::host

#endif // WORKERLET_HOST_OUTBOUND_CHANNEL_DISPATCHER_H
