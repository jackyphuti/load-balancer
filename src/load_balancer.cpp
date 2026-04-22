#include "load_balancer.hpp"

#include <asio/error.hpp>
#include <asio/write.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <iostream>
#include <sstream>
#include <utility>
#include <vector>

namespace l4lb {

namespace {

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

ProxySession::ProxySession(
    asio::io_context& io_ctx,
    tcp::socket client_socket,
    BackendPool& backend_pool,
    SessionTimeoutConfig timeout_cfg,
    StickyRuntimeConfig sticky_cfg,
    std::shared_ptr<MetricsCounters> metrics,
    std::shared_ptr<asio::ssl::context> tls_ctx,
    OnClose on_close)
    : io_ctx_(io_ctx),
      client_socket_(std::move(client_socket)),
      backend_socket_(io_ctx),
      connect_timer_(io_ctx),
      client_flow_timer_(io_ctx),
      backend_flow_timer_(io_ctx),
      backend_pool_(backend_pool),
      timeout_cfg_(timeout_cfg),
      sticky_cfg_(std::move(sticky_cfg)),
      metrics_(std::move(metrics)),
      tls_ctx_(std::move(tls_ctx)),
      on_close_(std::move(on_close)) {}

void ProxySession::start() {
    if (tls_ctx_) {
        tls_stream_ = std::make_unique<asio::ssl::stream<tcp::socket>>(std::move(client_socket_), *tls_ctx_);
        do_tls_handshake();
        return;
    }

    read_initial_from_client();
}

void ProxySession::request_stop() {
    close_both();
}

void ProxySession::arm_timer(asio::steady_timer& timer, std::chrono::steady_clock::duration duration, TimeoutKind kind) {
    auto self = shared_from_this();
    timer.expires_after(duration);
    timer.async_wait([self, kind](const asio::error_code& ec) {
        if (!ec) {
            if (self->metrics_) {
                if (kind == TimeoutKind::Connect) {
                    self->metrics_->timeout_connect.fetch_add(1);
                } else if (kind == TimeoutKind::Read) {
                    self->metrics_->timeout_read.fetch_add(1);
                } else {
                    self->metrics_->timeout_write.fetch_add(1);
                }
            }
            if (self->active_backend_) {
                self->backend_pool_.mark_backend_failure(self->active_backend_);
            }
            self->close_both();
        }
    });
}

void ProxySession::cancel_timer(asio::steady_timer& timer) {
    asio::error_code ignored;
    timer.cancel(ignored);
}

void ProxySession::do_tls_handshake() {
    auto self = shared_from_this();
    arm_timer(connect_timer_, timeout_cfg_.connect_timeout, TimeoutKind::Connect);

    tls_stream_->async_handshake(asio::ssl::stream_base::server, [self](const asio::error_code& ec) {
        self->cancel_timer(self->connect_timer_);
        if (ec) {
            self->close_both();
            return;
        }

        self->read_initial_from_client();
    });
}

void ProxySession::read_initial_from_client() {
    auto self = shared_from_this();
    arm_timer(client_flow_timer_, timeout_cfg_.read_timeout, TimeoutKind::Read);
    async_client_read_some(asio::buffer(initial_client_buf_), [self](const asio::error_code& ec, std::size_t bytes_read) {
        self->cancel_timer(self->client_flow_timer_);
        if (ec || bytes_read == 0) {
            self->close_both();
            return;
        }

        self->initial_bytes_read_ = bytes_read;
        self->start_after_client_ready();
    });
}

std::optional<std::string> ProxySession::parse_sticky_key_from_http(const std::string& request_data) const {
    const auto header_end = request_data.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        return std::nullopt;
    }

    const std::string headers = request_data.substr(0, header_end);
    const std::string sticky_header = to_lower(sticky_cfg_.header);

    std::istringstream in(headers);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        const auto colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }

        const std::string key = to_lower(line.substr(0, colon));
        std::string value = line.substr(colon + 1);
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
            value.erase(value.begin());
        }

        if (key == sticky_header && !value.empty()) {
            return value;
        }

        if (key == "cookie") {
            const std::string marker = "LBSTICKY=";
            const auto pos = value.find(marker);
            if (pos != std::string::npos) {
                const auto start = pos + marker.size();
                const auto end = value.find(';', start);
                return value.substr(start, end == std::string::npos ? std::string::npos : end - start);
            }
        }
    }

    return std::nullopt;
}

std::optional<std::string> ProxySession::build_sticky_key(const std::string& request_data) const {
    if (!sticky_cfg_.enabled) {
        return std::nullopt;
    }

    if (auto key = parse_sticky_key_from_http(request_data); key.has_value()) {
        return key;
    }

    const auto ip = client_ip_string();
    if (!ip.empty()) {
        return std::string("ip:") + ip;
    }

    return std::nullopt;
}

std::string ProxySession::client_ip_string() const {
    asio::error_code ec;
    if (tls_stream_) {
        const auto ep = tls_stream_->next_layer().remote_endpoint(ec);
        if (!ec) {
            return ep.address().to_string();
        }
        return std::string();
    }

    const auto ep = client_socket_.remote_endpoint(ec);
    if (!ec) {
        return ep.address().to_string();
    }
    return std::string();
}

void ProxySession::async_client_read_some(
    asio::mutable_buffer buffer,
    std::function<void(const asio::error_code&, std::size_t)> handler) {
    if (tls_stream_) {
        tls_stream_->async_read_some(buffer, std::move(handler));
        return;
    }
    client_socket_.async_read_some(buffer, std::move(handler));
}

void ProxySession::async_client_write(
    asio::const_buffer buffer,
    std::function<void(const asio::error_code&, std::size_t)> handler) {
    if (tls_stream_) {
        asio::async_write(*tls_stream_, buffer, std::move(handler));
        return;
    }
    asio::async_write(client_socket_, buffer, std::move(handler));
}

void ProxySession::start_after_client_ready() {
    const std::string request_head(initial_client_buf_.data(), initial_bytes_read_);
    sticky_key_ = build_sticky_key(request_head);
    connect_to_backend();
}

void ProxySession::connect_to_backend() {
    auto backend_opt = sticky_key_.has_value() ? backend_pool_.select_backend(sticky_key_)
                                               : backend_pool_.select_weighted_round_robin_healthy();
    if (!backend_opt.has_value()) {
        close_both();
        return;
    }

    active_backend_ = backend_opt.value();
    auto self = shared_from_this();
    arm_timer(connect_timer_, timeout_cfg_.connect_timeout, TimeoutKind::Connect);

    backend_socket_.async_connect(active_backend_->endpoint, [self](const asio::error_code& ec) {
        self->cancel_timer(self->connect_timer_);
        if (ec) {
            self->backend_pool_.mark_backend_failure(self->active_backend_);
            self->close_both();
            return;
        }

        self->backend_pool_.mark_backend_success(self->active_backend_);
        self->write_initial_to_backend();
    });
}

void ProxySession::write_initial_to_backend() {
    auto self = shared_from_this();
    if (initial_bytes_read_ == 0) {
        start_relay();
        return;
    }

    arm_timer(client_flow_timer_, timeout_cfg_.write_timeout, TimeoutKind::Write);
    asio::async_write(
        backend_socket_,
        asio::buffer(initial_client_buf_.data(), initial_bytes_read_),
        [self](const asio::error_code& ec, std::size_t /*bytes*/) {
            self->cancel_timer(self->client_flow_timer_);
            if (ec) {
                self->backend_pool_.mark_backend_failure(self->active_backend_);
                self->close_both();
                return;
            }

            self->start_relay();
        });
}

void ProxySession::start_relay() {
    read_from_client();
    read_from_backend();
}

void ProxySession::read_from_client() {
    auto self = shared_from_this();
    arm_timer(client_flow_timer_, timeout_cfg_.read_timeout, TimeoutKind::Read);

    async_client_read_some(
        asio::buffer(client_to_backend_buf_),
        [self](const asio::error_code& ec, std::size_t bytes_read) {
            self->cancel_timer(self->client_flow_timer_);
            if (ec || bytes_read == 0) {
                self->close_both();
                return;
            }
            self->write_to_backend(bytes_read);
        });
}

void ProxySession::write_to_backend(std::size_t bytes_read) {
    auto self = shared_from_this();
    arm_timer(client_flow_timer_, timeout_cfg_.write_timeout, TimeoutKind::Write);

    asio::async_write(
        backend_socket_,
        asio::buffer(client_to_backend_buf_.data(), bytes_read),
        [self](const asio::error_code& ec, std::size_t /*bytes_written*/) {
            self->cancel_timer(self->client_flow_timer_);
            if (ec) {
                self->backend_pool_.mark_backend_failure(self->active_backend_);
                self->close_both();
                return;
            }
            self->read_from_client();
        });
}

void ProxySession::read_from_backend() {
    auto self = shared_from_this();
    arm_timer(backend_flow_timer_, timeout_cfg_.read_timeout, TimeoutKind::Read);

    backend_socket_.async_read_some(
        asio::buffer(backend_to_client_buf_),
        [self](const asio::error_code& ec, std::size_t bytes_read) {
            self->cancel_timer(self->backend_flow_timer_);
            if (ec || bytes_read == 0) {
                if (ec && ec != asio::error::eof && ec != asio::error::operation_aborted) {
                    self->backend_pool_.mark_backend_failure(self->active_backend_);
                }
                self->close_both();
                return;
            }
            self->write_to_client(bytes_read);
        });
}

void ProxySession::write_to_client(std::size_t bytes_read) {
    auto self = shared_from_this();
    arm_timer(backend_flow_timer_, timeout_cfg_.write_timeout, TimeoutKind::Write);

    async_client_write(
        asio::buffer(backend_to_client_buf_.data(), bytes_read),
        [self](const asio::error_code& ec, std::size_t /*bytes_written*/) {
            self->cancel_timer(self->backend_flow_timer_);
            if (ec) {
                self->close_both();
                return;
            }
            self->read_from_backend();
        });
}

void ProxySession::close_both() {
    if (closed_.exchange(true)) {
        return;
    }

    cancel_timer(connect_timer_);
    cancel_timer(client_flow_timer_);
    cancel_timer(backend_flow_timer_);

    asio::error_code ignored;
    if (client_socket_.is_open()) {
        client_socket_.shutdown(tcp::socket::shutdown_both, ignored);
        client_socket_.close(ignored);
    }
    if (tls_stream_ && tls_stream_->next_layer().is_open()) {
        tls_stream_->next_layer().shutdown(tcp::socket::shutdown_both, ignored);
        tls_stream_->next_layer().close(ignored);
    }
    if (backend_socket_.is_open()) {
        backend_socket_.shutdown(tcp::socket::shutdown_both, ignored);
        backend_socket_.close(ignored);
    }

    if (on_close_) {
        on_close_(shared_from_this());
    }
}

LoadBalancer::LoadBalancer(
    asio::io_context& io_ctx,
    tcp::endpoint listen_endpoint,
    std::shared_ptr<BackendPool> backend_pool,
        SessionTimeoutConfig timeout_cfg,
        StickyRuntimeConfig sticky_cfg,
        std::chrono::seconds drain_timeout,
        std::shared_ptr<asio::ssl::context> tls_ctx)
    : io_ctx_(io_ctx),
      acceptor_(io_ctx, listen_endpoint),
      backend_pool_(std::move(backend_pool)),
            timeout_cfg_(timeout_cfg),
            sticky_cfg_(std::move(sticky_cfg)),
            drain_timeout_(drain_timeout),
            tls_ctx_(std::move(tls_ctx)),
            metrics_(std::make_shared<MetricsCounters>()) {}

void LoadBalancer::start() {
    running_.store(true);
    start_health_checks();
    do_accept();
}

void LoadBalancer::stop() {
    running_.store(false);

    asio::error_code ignored;
    acceptor_.cancel(ignored);
    acceptor_.close(ignored);

    const auto deadline = std::chrono::steady_clock::now() + drain_timeout_;
    {
        std::unique_lock<std::mutex> lock(sessions_mtx_);
        sessions_cv_.wait_until(lock, deadline, [this] { return sessions_.empty(); });
    }

    std::vector<std::shared_ptr<ProxySession>> sessions_snapshot;
    {
        std::lock_guard<std::mutex> lock(sessions_mtx_);
        sessions_snapshot.assign(sessions_.begin(), sessions_.end());
    }

    if (!sessions_snapshot.empty() && metrics_) {
        metrics_->forced_close_total.fetch_add(sessions_snapshot.size());
    }

    for (const auto& session : sessions_snapshot) {
        session->request_stop();
    }

    if (health_thread_.joinable()) {
        health_thread_.join();
    }
}

void LoadBalancer::do_accept() {
    acceptor_.async_accept([this](const asio::error_code& ec, tcp::socket socket) {
        if (!ec && running_.load()) {
            if (metrics_) {
                metrics_->session_total.fetch_add(1);
            }

            auto session = std::make_shared<ProxySession>(
                io_ctx_,
                std::move(socket),
                *backend_pool_,
                timeout_cfg_,
                sticky_cfg_,
                metrics_,
                tls_ctx_,
                [this](const std::shared_ptr<ProxySession>& s) { remove_session(s); });

            {
                std::lock_guard<std::mutex> lock(sessions_mtx_);
                sessions_.insert(session);
            }
            session->start();
        }

        if (running_.load()) {
            do_accept();
        }
    });
}

void LoadBalancer::remove_session(const std::shared_ptr<ProxySession>& session) {
    std::lock_guard<std::mutex> lock(sessions_mtx_);
    sessions_.erase(session);
    sessions_cv_.notify_all();
}

void LoadBalancer::start_health_checks() {
    health_thread_ = std::thread([this] { health_loop(); });
}

void LoadBalancer::health_loop() {
    using namespace std::chrono_literals;

    while (running_.load()) {
        for (const auto& backend : backend_pool_->all()) {
            const bool is_ok = probe_backend(backend->endpoint);
            if (is_ok) {
                backend_pool_->mark_backend_success(backend);
            } else {
                backend_pool_->mark_backend_failure(backend);
            }

            std::cout << "[health] " << backend->name << " "
                      << backend->endpoint.address().to_string() << ":" << backend->endpoint.port() << " => "
                      << (is_ok ? "UP" : "DOWN")
                      << (backend->circuit_open.load() ? " [CIRCUIT_OPEN]" : "")
                      << "\n";
        }

        std::this_thread::sleep_for(10s);
    }
}

bool LoadBalancer::probe_backend(const tcp::endpoint& endpoint) {
    try {
        asio::io_context probe_io;
        tcp::socket probe_socket(probe_io);

        probe_socket.connect(endpoint);

        asio::error_code ignored;
        probe_socket.shutdown(tcp::socket::shutdown_both, ignored);
        probe_socket.close(ignored);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::string LoadBalancer::metrics_json() const {
    const auto snaps = backend_pool_->snapshot();

    unsigned long long active_sessions = 0;
    {
        std::lock_guard<std::mutex> lock(sessions_mtx_);
        active_sessions = static_cast<unsigned long long>(sessions_.size());
    }

    std::ostringstream out;
    out << "{";
    out << "\"active_sessions\":" << active_sessions << ",";
    out << "\"session_total\":" << metrics_->session_total.load() << ",";
    out << "\"timeout_connect\":" << metrics_->timeout_connect.load() << ",";
    out << "\"timeout_read\":" << metrics_->timeout_read.load() << ",";
    out << "\"timeout_write\":" << metrics_->timeout_write.load() << ",";
    out << "\"forced_close_total\":" << metrics_->forced_close_total.load() << ",";
    out << "\"backends\":[";

    for (std::size_t i = 0; i < snaps.size(); ++i) {
        const auto& b = snaps[i];
        out << "{";
        out << "\"name\":\"" << b.name << "\",";
        out << "\"host\":\"" << b.host << "\",";
        out << "\"port\":" << b.port << ",";
        out << "\"weight\":" << b.weight << ",";
        out << "\"t\":" << (b.t ? "true" : "false") << ",";
        out << "\"healthy\":" << (b.healthy ? "true" : "false") << ",";
        out << "\"circuit_open\":" << (b.circuit_open ? "true" : "false") << ",";
        out << "\"consecutive_failures\":" << b.consecutive_failures;
        out << "}";
        if (i + 1 < snaps.size()) {
            out << ",";
        }
    }

    out << "]";
    out << "}";
    return out.str();
}

std::string LoadBalancer::metrics_prometheus() const {
    const auto snaps = backend_pool_->snapshot();

    unsigned long long active_sessions = 0;
    {
        std::lock_guard<std::mutex> lock(sessions_mtx_);
        active_sessions = static_cast<unsigned long long>(sessions_.size());
    }

    std::ostringstream out;
    out << "# HELP l4lb_active_sessions Current number of active proxy sessions.\n";
    out << "# TYPE l4lb_active_sessions gauge\n";
    out << "l4lb_active_sessions " << active_sessions << "\n";

    out << "# HELP l4lb_session_total Total accepted sessions.\n";
    out << "# TYPE l4lb_session_total counter\n";
    out << "l4lb_session_total " << metrics_->session_total.load() << "\n";

    out << "# HELP l4lb_timeout_connect_total Total connect timeout events.\n";
    out << "# TYPE l4lb_timeout_connect_total counter\n";
    out << "l4lb_timeout_connect_total " << metrics_->timeout_connect.load() << "\n";

    out << "# HELP l4lb_timeout_read_total Total read timeout events.\n";
    out << "# TYPE l4lb_timeout_read_total counter\n";
    out << "l4lb_timeout_read_total " << metrics_->timeout_read.load() << "\n";

    out << "# HELP l4lb_timeout_write_total Total write timeout events.\n";
    out << "# TYPE l4lb_timeout_write_total counter\n";
    out << "l4lb_timeout_write_total " << metrics_->timeout_write.load() << "\n";

    out << "# HELP l4lb_forced_close_total Total sessions force-closed after drain timeout.\n";
    out << "# TYPE l4lb_forced_close_total counter\n";
    out << "l4lb_forced_close_total " << metrics_->forced_close_total.load() << "\n";

    out << "# HELP l4lb_backend_healthy Backend health status (1=healthy, 0=unhealthy).\n";
    out << "# TYPE l4lb_backend_healthy gauge\n";
    out << "# HELP l4lb_backend_circuit_open Backend circuit breaker status (1=open, 0=closed).\n";
    out << "# TYPE l4lb_backend_circuit_open gauge\n";
    out << "# HELP l4lb_backend_consecutive_failures Backend consecutive failure count.\n";
    out << "# TYPE l4lb_backend_consecutive_failures gauge\n";
    out << "# HELP l4lb_backend_t Backend t flag (1=true, 0=false).\n";
    out << "# TYPE l4lb_backend_t gauge\n";

    for (const auto& b : snaps) {
        out << "l4lb_backend_healthy{name=\"" << b.name << "\",host=\"" << b.host << "\",port=\"" << b.port
            << "\",weight=\"" << b.weight << "\"} " << (b.healthy ? 1 : 0) << "\n";
        out << "l4lb_backend_circuit_open{name=\"" << b.name << "\",host=\"" << b.host << "\",port=\""
            << b.port << "\"} " << (b.circuit_open ? 1 : 0) << "\n";
        out << "l4lb_backend_consecutive_failures{name=\"" << b.name << "\",host=\"" << b.host
            << "\",port=\"" << b.port << "\"} " << b.consecutive_failures << "\n";
        out << "l4lb_backend_t{name=\"" << b.name << "\",host=\"" << b.host << "\",port=\"" << b.port
            << "\"} " << (b.t ? 1 : 0) << "\n";
    }

    return out.str();
}

std::string LoadBalancer::metrics_t_json() const {
    const auto snaps = backend_pool_->snapshot();

    std::ostringstream out;
    out << "{";
    out << "\"path\":\"/t\",";
    out << "\"backends\":[";

    bool first = true;
    for (const auto& b : snaps) {
        if (!first) {
            out << ",";
        }
        first = false;

        out << "{";
        out << "\"name\":\"" << b.name << "\",";
        out << "\"host\":\"" << b.host << "\",";
        out << "\"port\":" << b.port << ",";
        out << "\"t\":" << (b.t ? "true" : "false") << ",";
        out << "\"healthy\":" << (b.healthy ? "true" : "false");
        out << "}";
    }

    out << "]";
    out << "}";
    return out.str();
}

}  // namespace l4lb
