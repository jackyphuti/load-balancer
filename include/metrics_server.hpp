#pragma once

#include <asio.hpp>

#include <functional>
#include <memory>
#include <string>

namespace l4lb {

class MetricsSession : public std::enable_shared_from_this<MetricsSession> {
public:
    MetricsSession(
        asio::ip::tcp::socket socket,
        std::function<std::string()> json_payload_fn,
        std::function<std::string()> prometheus_payload_fn,
        std::function<std::string()> t_payload_fn);
    void start();

private:
    void read_request();
    void write_response(const std::string& payload, const std::string& content_type, const std::string& status_line);
    std::string extract_path() const;

    asio::ip::tcp::socket socket_;
    std::function<std::string()> json_payload_fn_;
    std::function<std::string()> prometheus_payload_fn_;
    std::function<std::string()> t_payload_fn_;
    std::string request_buf_;
};

class MetricsServer {
public:
    MetricsServer(
        asio::io_context& io_ctx,
        asio::ip::tcp::endpoint endpoint,
        std::function<std::string()> json_payload_fn,
        std::function<std::string()> prometheus_payload_fn,
        std::function<std::string()> t_payload_fn);
    void start();
    void stop();

private:
    void do_accept();

    asio::ip::tcp::acceptor acceptor_;
    std::function<std::string()> json_payload_fn_;
    std::function<std::string()> prometheus_payload_fn_;
    std::function<std::string()> t_payload_fn_;
    bool running_{false};
};

}  // namespace l4lb
