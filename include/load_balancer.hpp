#pragma once

#include "backend_pool.hpp"

#include <asio.hpp>
#include <asio/ssl.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>

namespace l4lb {

struct SessionTimeoutConfig {
    std::chrono::seconds connect_timeout{3};
    std::chrono::seconds read_timeout{15};
    std::chrono::seconds write_timeout{15};
};

struct StickyRuntimeConfig {
    bool enabled{false};
    std::string header{"x-session-id"};
};

struct MetricsCounters {
    std::atomic<unsigned long long> session_total{0};
    std::atomic<unsigned long long> timeout_connect{0};
    std::atomic<unsigned long long> timeout_read{0};
    std::atomic<unsigned long long> timeout_write{0};
    std::atomic<unsigned long long> forced_close_total{0};
};

class ProxySession : public std::enable_shared_from_this<ProxySession> {
public:
    using OnClose = std::function<void(const std::shared_ptr<ProxySession>&)>;

    ProxySession(
        asio::io_context& io_ctx,
        tcp::socket client_socket,
        BackendPool& backend_pool,
        SessionTimeoutConfig timeout_cfg,
        StickyRuntimeConfig sticky_cfg,
        std::shared_ptr<MetricsCounters> metrics,
        std::shared_ptr<asio::ssl::context> tls_ctx,
        OnClose on_close);

    void start();
    void request_stop();

private:
    enum class TimeoutKind { Connect, Read, Write };

    void arm_timer(asio::steady_timer& timer, std::chrono::steady_clock::duration duration, TimeoutKind kind);
    void cancel_timer(asio::steady_timer& timer);
    void start_after_client_ready();
    void do_tls_handshake();
    void read_initial_from_client();
    std::optional<std::string> parse_sticky_key_from_http(const std::string& request_data) const;
    std::optional<std::string> build_sticky_key(const std::string& request_data) const;
    std::string client_ip_string() const;
    void async_client_read_some(asio::mutable_buffer buffer, std::function<void(const asio::error_code&, std::size_t)> handler);
    void async_client_write(asio::const_buffer buffer, std::function<void(const asio::error_code&, std::size_t)> handler);
    void connect_to_backend();
    void write_initial_to_backend();
    void start_relay();
    void read_from_client();
    void write_to_backend(std::size_t bytes_read);
    void read_from_backend();
    void write_to_client(std::size_t bytes_read);
    void close_both();

    asio::io_context& io_ctx_;
    tcp::socket client_socket_;
    std::unique_ptr<asio::ssl::stream<tcp::socket>> tls_stream_;
    tcp::socket backend_socket_;
    asio::steady_timer connect_timer_;
    asio::steady_timer client_flow_timer_;
    asio::steady_timer backend_flow_timer_;
    BackendPool& backend_pool_;
    SessionTimeoutConfig timeout_cfg_;
    StickyRuntimeConfig sticky_cfg_;
    std::shared_ptr<MetricsCounters> metrics_;
    std::shared_ptr<asio::ssl::context> tls_ctx_;
    OnClose on_close_;
    std::shared_ptr<BackendState> active_backend_;
    std::optional<std::string> sticky_key_;
    std::atomic_bool closed_{false};
    std::size_t initial_bytes_read_{0};
    std::array<char, 8192> initial_client_buf_{};

    std::array<char, 8192> client_to_backend_buf_{};
    std::array<char, 8192> backend_to_client_buf_{};
};

class LoadBalancer {
public:
    LoadBalancer(
        asio::io_context& io_ctx,
        tcp::endpoint listen_endpoint,
        std::shared_ptr<BackendPool> backend_pool,
        SessionTimeoutConfig timeout_cfg = {},
        StickyRuntimeConfig sticky_cfg = {},
        std::chrono::seconds drain_timeout = std::chrono::seconds(10),
        std::shared_ptr<asio::ssl::context> tls_ctx = nullptr);

    void start();
    void stop();
    std::string metrics_json() const;
    std::string metrics_prometheus() const;
    std::string metrics_t_json() const;

private:
    void do_accept();
    void remove_session(const std::shared_ptr<ProxySession>& session);
    void start_health_checks();
    void health_loop();
    bool probe_backend(const tcp::endpoint& endpoint);

    asio::io_context& io_ctx_;
    tcp::acceptor acceptor_;
    std::shared_ptr<BackendPool> backend_pool_;
    SessionTimeoutConfig timeout_cfg_;
    StickyRuntimeConfig sticky_cfg_;
    std::chrono::seconds drain_timeout_;
    std::shared_ptr<asio::ssl::context> tls_ctx_;
    std::shared_ptr<MetricsCounters> metrics_;
    std::unordered_set<std::shared_ptr<ProxySession>> sessions_;
    mutable std::mutex sessions_mtx_;
    std::condition_variable sessions_cv_;

    std::atomic_bool running_{false};
    std::thread health_thread_;
};

}  // namespace l4lb
