#include "metrics_server.hpp"

#include <asio/error.hpp>

#include <sstream>
#include <utility>

namespace l4lb {

MetricsSession::MetricsSession(
        asio::ip::tcp::socket socket,
        std::function<std::string()> json_payload_fn,
        std::function<std::string()> prometheus_payload_fn,
        std::function<std::string()> t_payload_fn)
        : socket_(std::move(socket)),
            json_payload_fn_(std::move(json_payload_fn)),
            prometheus_payload_fn_(std::move(prometheus_payload_fn)),
            t_payload_fn_(std::move(t_payload_fn)) {}

void MetricsSession::start() {
    read_request();
}

void MetricsSession::read_request() {
    auto self = shared_from_this();
    asio::async_read_until(
        socket_,
        asio::dynamic_buffer(request_buf_),
        "\r\n\r\n",
        [self](const asio::error_code& ec, std::size_t /*bytes*/) {
            if (ec) {
                return;
            }

            const std::string path = self->extract_path();
            if (path == "/metrics") {
                self->write_response(
                    self->prometheus_payload_fn_(),
                    "text/plain; version=0.0.4; charset=utf-8",
                    "HTTP/1.1 200 OK");
                return;
            }

            if (path == "/" || path == "/json") {
                self->write_response(self->json_payload_fn_(), "application/json", "HTTP/1.1 200 OK");
                return;
            }

            if (path == "/t") {
                self->write_response(self->t_payload_fn_(), "application/json", "HTTP/1.1 200 OK");
                return;
            }

            self->write_response("{\"error\":\"not found\"}", "application/json", "HTTP/1.1 404 Not Found");
        });
}

std::string MetricsSession::extract_path() const {
    std::istringstream in(request_buf_);
    std::string request_line;
    std::getline(in, request_line);
    if (!request_line.empty() && request_line.back() == '\r') {
        request_line.pop_back();
    }

    std::istringstream rl(request_line);
    std::string method;
    std::string path;
    rl >> method >> path;
    return path.empty() ? std::string("/") : path;
}

void MetricsSession::write_response(const std::string& payload, const std::string& content_type, const std::string& status_line) {
    auto self = shared_from_this();

    std::string response = status_line + "\r\n";
    response += "Content-Type: " + content_type + "\r\n";
    response += "Connection: close\r\n";
    response += "Content-Length: " + std::to_string(payload.size()) + "\r\n\r\n";
    response += payload;

    asio::async_write(
        socket_,
        asio::buffer(response),
        [self](const asio::error_code& /*ec*/, std::size_t /*bytes*/) {
            asio::error_code ignored;
            self->socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
            self->socket_.close(ignored);
        });
}

MetricsServer::MetricsServer(
        asio::io_context& io_ctx,
        asio::ip::tcp::endpoint endpoint,
        std::function<std::string()> json_payload_fn,
        std::function<std::string()> prometheus_payload_fn,
        std::function<std::string()> t_payload_fn)
        : acceptor_(io_ctx, endpoint),
            json_payload_fn_(std::move(json_payload_fn)),
            prometheus_payload_fn_(std::move(prometheus_payload_fn)),
            t_payload_fn_(std::move(t_payload_fn)) {}

void MetricsServer::start() {
    running_ = true;
    do_accept();
}

void MetricsServer::stop() {
    running_ = false;
    asio::error_code ignored;
    acceptor_.cancel(ignored);
    acceptor_.close(ignored);
}

void MetricsServer::do_accept() {
    acceptor_.async_accept([this](const asio::error_code& ec, asio::ip::tcp::socket socket) {
        if (!ec && running_) {
            std::make_shared<MetricsSession>(std::move(socket), json_payload_fn_, prometheus_payload_fn_, t_payload_fn_)->start();
        }

        if (running_) {
            do_accept();
        }
    });
}

}  // namespace l4lb
