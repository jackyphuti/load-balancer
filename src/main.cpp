#include "config.hpp"
#include "load_balancer.hpp"
#include "metrics_server.hpp"

#include <asio.hpp>
#include <asio/ssl.hpp>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    try {
        const std::string default_config_path = "config/config.json";

        auto getenv_string = [](const char* name) -> std::optional<std::string> {
            const char* value = std::getenv(name);
            if (value == nullptr || *value == '\0') {
                return std::nullopt;
            }
            return std::string(value);
        };

        auto parse_port = [](const std::string& value, const std::string& name) -> unsigned short {
            std::size_t consumed = 0;
            const int port = std::stoi(value, &consumed);
            if (consumed != value.size() || port < 1 || port > 65535) {
                throw std::runtime_error(name + " must be an integer in range 1..65535");
            }
            return static_cast<unsigned short>(port);
        };

        if (argc > 1) {
            const std::string arg1 = argv[1];
            if (arg1 == "--help" || arg1 == "-h") {
                std::cout << "Usage:\n";
                std::cout << "  ./build/layer4_lb [config-path]\n";
                std::cout << "  ./build/layer4_lb --check-config [config-path]\n";
                std::cout << "  ./build/layer4_lb --print-endpoints [config-path]\n";
                std::cout << "\n";
                std::cout << "Examples:\n";
                std::cout << "  ./build/layer4_lb\n";
                std::cout << "  ./build/layer4_lb config/lb.yaml\n";
                std::cout << "  ./build/layer4_lb --check-config config/config.json\n";
                std::cout << "  ./build/layer4_lb --print-endpoints config/config.json\n";
                std::cout << "\n";
                std::cout << "Render:\n";
                std::cout << "  Deploy as a Docker Web Service. Render will inject PORT automatically.\n";
                return 0;
            }

            if (arg1 == "--check-config") {
                const std::string check_path = (argc > 2) ? argv[2] : default_config_path;
                const l4lb::AppConfig app_cfg = l4lb::load_config_file(check_path);

                std::cout << "Config check passed: " << check_path << "\n";
                std::cout << "Listen: " << app_cfg.listen.host << ":" << app_cfg.listen.port << "\n";
                std::cout << "Backends: " << app_cfg.backends.size() << "\n";
                std::cout << "Metrics: " << app_cfg.metrics.host << ":" << app_cfg.metrics.port << "\n";
                return 0;
            }

            if (arg1 == "--print-endpoints") {
                const std::string print_path = (argc > 2) ? argv[2] : default_config_path;
                const l4lb::AppConfig app_cfg = l4lb::load_config_file(print_path);
                const auto render_external_url = getenv_string("RENDER_EXTERNAL_URL");
                const auto port_env = getenv_string("PORT");
                const unsigned short public_port = port_env.has_value() ? parse_port(*port_env, "PORT") : app_cfg.listen.port;
                const std::string app_url = render_external_url.has_value()
                    ? *render_external_url
                    : std::string("http://") + app_cfg.listen.host + ":" + std::to_string(public_port);

                std::cout << "Share this with your frontend team:\n";
                std::cout << "App URL: " << app_url << "\n";
                std::cout << "JSON status: http://" << app_cfg.metrics.host << ':' << app_cfg.metrics.port << "/\n";
                std::cout << "Prometheus metrics: http://" << app_cfg.metrics.host << ':' << app_cfg.metrics.port
                          << "/metrics\n";
                std::cout << "Config preflight: ./build/layer4_lb --check-config " << print_path << "\n";
                std::cout << "Backends:\n";
                for (const auto& backend : app_cfg.backends) {
                    std::cout << " - " << backend.endpoint.address().to_string() << ':' << backend.endpoint.port()
                              << " (weight=" << backend.weight << ", t=" << (backend.t ? "true" : "false")
                              << ")\n";
                }
                return 0;
            }
        }

        asio::io_context io_ctx;
        const std::string config_path = (argc > 1) ? argv[1] : default_config_path;
        const l4lb::AppConfig app_cfg = l4lb::load_config_file(config_path);

        l4lb::ListenerConfig listener_cfg = app_cfg.listen;
        if (const auto port_env = getenv_string("PORT"); port_env.has_value()) {
            listener_cfg.port = parse_port(*port_env, "PORT");
        }

        l4lb::MetricsConfig metrics_cfg = app_cfg.metrics;
        if (const auto metrics_port_env = getenv_string("METRICS_PORT"); metrics_port_env.has_value()) {
            metrics_cfg.port = parse_port(*metrics_port_env, "METRICS_PORT");
        }

        const bool disable_metrics = getenv_string("DISABLE_METRICS_SERVER").has_value();

        auto pool = std::make_shared<l4lb::BackendPool>(app_cfg.backends, app_cfg.circuit_breaker);

        std::shared_ptr<asio::ssl::context> tls_ctx;
        if (app_cfg.tls.enabled) {
            tls_ctx = std::make_shared<asio::ssl::context>(asio::ssl::context::tls_server);
            tls_ctx->set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 |
                                 asio::ssl::context::no_sslv3 | asio::ssl::context::single_dh_use);
            tls_ctx->use_certificate_chain_file(app_cfg.tls.cert_file);
            tls_ctx->use_private_key_file(app_cfg.tls.key_file, asio::ssl::context::pem);
        }

        l4lb::StickyRuntimeConfig sticky_cfg;
        sticky_cfg.enabled = app_cfg.sticky.enabled;
        sticky_cfg.header = app_cfg.sticky.header;

        l4lb::LoadBalancer lb(
            io_ctx,
            asio::ip::tcp::endpoint(asio::ip::make_address(listener_cfg.host), listener_cfg.port),
            pool,
            app_cfg.timeouts,
            sticky_cfg,
            std::chrono::seconds(app_cfg.shutdown.drain_timeout_seconds),
            tls_ctx);

        std::unique_ptr<l4lb::MetricsServer> metrics;
        if (!disable_metrics) {
            metrics = std::make_unique<l4lb::MetricsServer>(
                io_ctx,
                asio::ip::tcp::endpoint(asio::ip::make_address(metrics_cfg.host), metrics_cfg.port),
                [&lb]() { return lb.metrics_json(); },
                [&lb]() { return lb.metrics_prometheus(); },
                [&lb]() { return lb.metrics_t_json(); });
        }

        asio::signal_set signals(io_ctx, SIGINT, SIGTERM);
        signals.async_wait([&](const asio::error_code& /*ec*/, int /*signal_number*/) {
            std::cout << "Shutdown signal received, draining sessions...\n";
            if (metrics) {
                metrics->stop();
            }
            lb.stop();
            io_ctx.stop();
        });

        lb.start();
        if (metrics) {
            metrics->start();
        }

        std::cout << "Layer 4 load balancer listening on " << listener_cfg.host << ":" << listener_cfg.port << "\n";
        std::cout << "Metrics endpoint on " << (metrics ? metrics_cfg.host : std::string("disabled")) << ":"
                  << (metrics ? std::to_string(metrics_cfg.port) : std::string("n/a")) << "\n";
        std::cout << "TLS termination: " << (app_cfg.tls.enabled ? "enabled" : "disabled") << "\n";

        io_ctx.run();
        if (metrics) {
            metrics->stop();
        }
        lb.stop();
    } catch (const std::exception& ex) {
        std::cerr << "Fatal error: " << ex.what() << "\n";
        return 1;
    }

    return 0;
}
