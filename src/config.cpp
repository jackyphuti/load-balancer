#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

namespace l4lb {
namespace {

std::string read_text_file(const std::string& file_path) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
        throw std::runtime_error("Unable to open config file: " + file_path);
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

std::string trim(std::string s) {
    auto not_space = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
    s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
    return s;
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

void append_error(std::vector<std::string>& errors, const std::string& msg) {
    errors.push_back(msg);
}

void throw_if_errors(const std::vector<std::string>& errors) {
    if (errors.empty()) {
        return;
    }

    std::ostringstream out;
    out << "Invalid JSON config:";
    for (const auto& e : errors) {
        out << "\n - " << e;
    }
    throw std::runtime_error(out.str());
}

void validate_json_schema(const nlohmann::json& j) {
    std::vector<std::string> errors;

    if (!j.is_object()) {
        append_error(errors, "root must be a JSON object");
        throw_if_errors(errors);
    }

    if (!j.contains("backends")) {
        append_error(errors, "missing required key: backends");
    } else if (!j["backends"].is_array()) {
        append_error(errors, "backends must be an array");
    } else if (j["backends"].empty()) {
        append_error(errors, "backends must contain at least one backend");
    } else {
        for (std::size_t i = 0; i < j["backends"].size(); ++i) {
            const auto& b = j["backends"][i];
            const std::string prefix = "backends[" + std::to_string(i) + "]";

            if (!b.is_object()) {
                append_error(errors, prefix + " must be an object");
                continue;
            }
            if (!b.contains("host") || !b["host"].is_string() || b["host"].get<std::string>().empty()) {
                append_error(errors, prefix + ".host must be a non-empty string");
            }
            if (!b.contains("port") || !b["port"].is_number_integer()) {
                append_error(errors, prefix + ".port must be an integer in range 1..65535");
            } else {
                const int port = b["port"].get<int>();
                if (port <= 0 || port > 65535) {
                    append_error(errors, prefix + ".port must be in range 1..65535");
                }
            }
            if (b.contains("weight")) {
                if (!b["weight"].is_number_integer()) {
                    append_error(errors, prefix + ".weight must be an integer >= 1");
                } else if (b["weight"].get<int>() < 1) {
                    append_error(errors, prefix + ".weight must be >= 1");
                }
            }
            if (b.contains("t") && !b["t"].is_boolean()) {
                append_error(errors, prefix + ".t must be boolean");
            }
        }
    }

    if (j.contains("listen") && !j["listen"].is_object()) {
        append_error(errors, "listen must be an object");
    }
    if (j.contains("listen") && j["listen"].is_object()) {
        const auto& listen = j["listen"];
        if (listen.contains("host") && !listen["host"].is_string()) {
            append_error(errors, "listen.host must be a string");
        }
        if (listen.contains("port") && !listen["port"].is_number_integer()) {
            append_error(errors, "listen.port must be an integer in range 1..65535");
        }
    }

    if (j.contains("metrics") && !j["metrics"].is_object()) {
        append_error(errors, "metrics must be an object");
    }
    if (j.contains("metrics") && j["metrics"].is_object()) {
        const auto& metrics = j["metrics"];
        if (metrics.contains("host") && !metrics["host"].is_string()) {
            append_error(errors, "metrics.host must be a string");
        }
        if (metrics.contains("port") && !metrics["port"].is_number_integer()) {
            append_error(errors, "metrics.port must be an integer in range 1..65535");
        }
    }

    if (j.contains("shutdown") && !j["shutdown"].is_object()) {
        append_error(errors, "shutdown must be an object");
    }
    if (j.contains("timeouts") && !j["timeouts"].is_object()) {
        append_error(errors, "timeouts must be an object");
    }
    if (j.contains("circuit_breaker") && !j["circuit_breaker"].is_object()) {
        append_error(errors, "circuit_breaker must be an object");
    }
    if (j.contains("sticky") && !j["sticky"].is_object()) {
        append_error(errors, "sticky must be an object");
    }
    if (j.contains("tls") && !j["tls"].is_object()) {
        append_error(errors, "tls must be an object");
    }

    throw_if_errors(errors);
}

void validate_runtime_config(const AppConfig& cfg) {
    if (cfg.listen.host.empty()) {
        throw std::runtime_error("Invalid config: listen.host cannot be empty");
    }
    if (cfg.listen.port == 0) {
        throw std::runtime_error("Invalid config: listen.port must be in range 1..65535");
    }
    if (cfg.metrics.host.empty()) {
        throw std::runtime_error("Invalid config: metrics.host cannot be empty");
    }
    if (cfg.metrics.port == 0) {
        throw std::runtime_error("Invalid config: metrics.port must be in range 1..65535");
    }
    if (cfg.shutdown.drain_timeout_seconds < 0) {
        throw std::runtime_error("Invalid config: shutdown.drain_timeout_seconds must be >= 0");
    }
    if (cfg.timeouts.connect_timeout.count() <= 0 || cfg.timeouts.read_timeout.count() <= 0 ||
        cfg.timeouts.write_timeout.count() <= 0) {
        throw std::runtime_error("Invalid config: all timeout values must be > 0 seconds");
    }
    if (cfg.circuit_breaker.failure_threshold < 1 || cfg.circuit_breaker.open_for.count() < 1) {
        throw std::runtime_error("Invalid config: circuit_breaker.failure_threshold and open_for_seconds must be >= 1");
    }
    if (cfg.backends.empty()) {
        throw std::runtime_error("Invalid config: must define at least one backend");
    }
    for (std::size_t i = 0; i < cfg.backends.size(); ++i) {
        const auto& b = cfg.backends[i];
        if (b.endpoint.port() == 0) {
            throw std::runtime_error("Invalid config: backend[" + std::to_string(i) + "].port must be in range 1..65535");
        }
        if (b.weight < 1) {
            throw std::runtime_error("Invalid config: backend[" + std::to_string(i) + "].weight must be >= 1");
        }
    }
}

void parse_json_config(const std::string& text, AppConfig& cfg) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const nlohmann::json::parse_error& e) {
        throw std::runtime_error(std::string("Invalid JSON syntax: ") + e.what());
    }

    validate_json_schema(j);

    if (j.contains("listen") && j["listen"].is_object()) {
        const auto& listen = j["listen"];
        cfg.listen.host = listen.value("host", cfg.listen.host);
        cfg.listen.port = static_cast<unsigned short>(listen.value("port", static_cast<int>(cfg.listen.port)));
    } else {
        cfg.listen.host = j.value("listen_host", cfg.listen.host);
        cfg.listen.port = static_cast<unsigned short>(j.value("listen_port", static_cast<int>(cfg.listen.port)));
    }

    if (j.contains("metrics") && j["metrics"].is_object()) {
        const auto& metrics = j["metrics"];
        cfg.metrics.host = metrics.value("host", cfg.metrics.host);
        cfg.metrics.port = static_cast<unsigned short>(metrics.value("port", static_cast<int>(cfg.metrics.port)));
    } else {
        cfg.metrics.host = j.value("metrics_host", cfg.metrics.host);
        cfg.metrics.port = static_cast<unsigned short>(j.value("metrics_port", static_cast<int>(cfg.metrics.port)));
    }

    if (j.contains("shutdown") && j["shutdown"].is_object()) {
        const auto& shutdown = j["shutdown"];
        cfg.shutdown.drain_timeout_seconds = shutdown.value("drain_timeout_seconds", cfg.shutdown.drain_timeout_seconds);
    } else {
        cfg.shutdown.drain_timeout_seconds = j.value("drain_timeout_seconds", cfg.shutdown.drain_timeout_seconds);
    }

    if (j.contains("timeouts") && j["timeouts"].is_object()) {
        const auto& timeouts = j["timeouts"];
        cfg.timeouts.connect_timeout = std::chrono::seconds(timeouts.value(
            "connect_timeout_seconds", static_cast<int>(cfg.timeouts.connect_timeout.count())));
        cfg.timeouts.read_timeout = std::chrono::seconds(timeouts.value(
            "read_timeout_seconds", static_cast<int>(cfg.timeouts.read_timeout.count())));
        cfg.timeouts.write_timeout = std::chrono::seconds(timeouts.value(
            "write_timeout_seconds", static_cast<int>(cfg.timeouts.write_timeout.count())));
    } else {
        cfg.timeouts.connect_timeout = std::chrono::seconds(j.value(
            "connect_timeout_seconds", static_cast<int>(cfg.timeouts.connect_timeout.count())));
        cfg.timeouts.read_timeout = std::chrono::seconds(j.value(
            "read_timeout_seconds", static_cast<int>(cfg.timeouts.read_timeout.count())));
        cfg.timeouts.write_timeout = std::chrono::seconds(j.value(
            "write_timeout_seconds", static_cast<int>(cfg.timeouts.write_timeout.count())));
    }

    if (j.contains("circuit_breaker") && j["circuit_breaker"].is_object()) {
        const auto& cb = j["circuit_breaker"];
        cfg.circuit_breaker.failure_threshold = cb.value("failure_threshold", cfg.circuit_breaker.failure_threshold);
        cfg.circuit_breaker.open_for = std::chrono::seconds(cb.value(
            "open_for_seconds", static_cast<int>(cfg.circuit_breaker.open_for.count())));
    } else {
        cfg.circuit_breaker.failure_threshold = j.value("failure_threshold", cfg.circuit_breaker.failure_threshold);
        cfg.circuit_breaker.open_for = std::chrono::seconds(j.value(
            "open_for_seconds", static_cast<int>(cfg.circuit_breaker.open_for.count())));
    }

    if (j.contains("sticky") && j["sticky"].is_object()) {
        const auto& sticky = j["sticky"];
        cfg.sticky.enabled = sticky.value("enabled", cfg.sticky.enabled);
        cfg.sticky.header = sticky.value("header", cfg.sticky.header);
    } else {
        cfg.sticky.enabled = j.value("sticky_enabled", cfg.sticky.enabled);
        cfg.sticky.header = j.value("sticky_header", cfg.sticky.header);
    }

    if (j.contains("tls") && j["tls"].is_object()) {
        const auto& tls = j["tls"];
        cfg.tls.enabled = tls.value("enabled", cfg.tls.enabled);
        cfg.tls.cert_file = tls.value("cert_file", cfg.tls.cert_file);
        cfg.tls.key_file = tls.value("key_file", cfg.tls.key_file);
    } else {
        cfg.tls.enabled = j.value("tls_enabled", cfg.tls.enabled);
        cfg.tls.cert_file = j.value("tls_cert_file", cfg.tls.cert_file);
        cfg.tls.key_file = j.value("tls_key_file", cfg.tls.key_file);
    }

    cfg.backends.clear();
    if (!j.contains("backends") || !j["backends"].is_array()) {
        return;
    }

    for (const auto& backend : j["backends"]) {
        if (!backend.is_object()) {
            continue;
        }

        const std::string host = backend.value("host", std::string("127.0.0.1"));
        const int port = backend.value("port", 0);
        if (port <= 0 || port > 65535) {
            continue;
        }

        BackendConfig cfg_backend;
        cfg_backend.endpoint = {asio::ip::make_address(host), static_cast<unsigned short>(port)};
        cfg_backend.weight = backend.value("weight", 1);
        cfg_backend.t = backend.value("t", false);
        cfg.backends.push_back(std::move(cfg_backend));
    }
}

void parse_yaml_config(const std::string& text, AppConfig& cfg) {
    cfg.backends.clear();

    std::istringstream in(text);
    std::string line;

    std::vector<std::string> errors;
    std::string current_section;
    int line_no = 0;

    struct PendingBackend {
        std::optional<std::string> host;
        std::optional<int> port;
        int weight{1};
        bool t{false};
        int start_line{0};
    };

    PendingBackend pending_backend;
    bool in_backend = false;

    auto parse_int_field = [&errors](const std::string& value, const std::string& field, int ln) -> std::optional<int> {
        try {
            size_t idx = 0;
            int out = std::stoi(value, &idx);
            if (idx != value.size()) {
                append_error(errors, "line " + std::to_string(ln) + ": " + field + " must be an integer");
                return std::nullopt;
            }
            return out;
        } catch (const std::exception&) {
            append_error(errors, "line " + std::to_string(ln) + ": " + field + " must be an integer");
            return std::nullopt;
        }
    };

    auto parse_bool_field = [&errors](const std::string& value, const std::string& field, int ln) -> std::optional<bool> {
        const std::string lower = to_lower(value);
        if (lower == "true") {
            return true;
        }
        if (lower == "false") {
            return false;
        }
        append_error(errors, "line " + std::to_string(ln) + ": " + field + " must be true or false");
        return std::nullopt;
    };

    auto flush_pending_backend = [&]() {
        if (!in_backend) {
            return;
        }

        const int ln = pending_backend.start_line;
        if (!pending_backend.host.has_value() || pending_backend.host->empty()) {
            append_error(errors, "line " + std::to_string(ln) + ": backend.host is required");
        }
        if (!pending_backend.port.has_value()) {
            append_error(errors, "line " + std::to_string(ln) + ": backend.port is required");
        } else if (*pending_backend.port <= 0 || *pending_backend.port > 65535) {
            append_error(errors, "line " + std::to_string(ln) + ": backend.port must be in range 1..65535");
        }
        if (pending_backend.weight < 1) {
            append_error(errors, "line " + std::to_string(ln) + ": backend.weight must be >= 1");
        }

        if (pending_backend.host.has_value() && pending_backend.port.has_value() && pending_backend.weight >= 1 &&
            *pending_backend.port > 0 && *pending_backend.port <= 65535) {
            try {
                BackendConfig b;
                b.endpoint = {asio::ip::make_address(*pending_backend.host), static_cast<unsigned short>(*pending_backend.port)};
                b.weight = pending_backend.weight;
                b.t = pending_backend.t;
                cfg.backends.push_back(std::move(b));
            } catch (const std::exception& e) {
                append_error(errors, "line " + std::to_string(ln) + ": invalid backend.host address: " + std::string(e.what()));
            }
        }

        in_backend = false;
    };

    while (std::getline(in, line)) {
        ++line_no;
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') {
            continue;
        }

        if (t == "listen:" || t == "metrics:" || t == "timeouts:" || t == "circuit_breaker:" || t == "sticky:" ||
            t == "tls:" || t == "shutdown:" || t == "backends:") {
            if (current_section == "backends" && t != "backends:") {
                flush_pending_backend();
            }
            current_section = to_lower(t.substr(0, t.size() - 1));
            continue;
        }

        if (current_section.empty()) {
            append_error(errors, "line " + std::to_string(line_no) + ": key-value found before section header");
            continue;
        }

        if (current_section == "backends") {
            if (t.rfind("- ", 0) == 0) {
                flush_pending_backend();
                in_backend = true;
                pending_backend = PendingBackend{};
                pending_backend.start_line = line_no;

                std::string first_kv = trim(t.substr(2));
                if (!first_kv.empty()) {
                    if (first_kv.find(':') == std::string::npos) {
                        append_error(errors, "line " + std::to_string(line_no) + ": backend item must be key: value");
                    } else {
                        const auto k = trim(first_kv.substr(0, first_kv.find(':')));
                        const auto v = trim(first_kv.substr(first_kv.find(':') + 1));
                        if (k == "host") {
                            pending_backend.host = v;
                        } else if (k == "port") {
                            if (auto pv = parse_int_field(v, "backend.port", line_no); pv.has_value()) {
                                pending_backend.port = *pv;
                            }
                        } else if (k == "weight") {
                            if (auto w = parse_int_field(v, "backend.weight", line_no); w.has_value()) {
                                pending_backend.weight = *w;
                            }
                        } else if (k == "t") {
                            if (auto bv = parse_bool_field(v, "backend.t", line_no); bv.has_value()) {
                                pending_backend.t = *bv;
                            }
                        } else {
                            append_error(errors, "line " + std::to_string(line_no) + ": unknown backend key: " + k);
                        }
                    }
                }
                continue;
            }

            if (!in_backend) {
                append_error(errors, "line " + std::to_string(line_no) + ": backend key-value must start with '- '");
                continue;
            }

            if (t.find(':') == std::string::npos) {
                append_error(errors, "line " + std::to_string(line_no) + ": backend entry must be key: value");
                continue;
            }

            const auto k = trim(t.substr(0, t.find(':')));
            const auto v = trim(t.substr(t.find(':') + 1));
            if (k == "host") {
                pending_backend.host = v;
            } else if (k == "port") {
                if (auto pv = parse_int_field(v, "backend.port", line_no); pv.has_value()) {
                    pending_backend.port = *pv;
                }
            } else if (k == "weight") {
                if (auto w = parse_int_field(v, "backend.weight", line_no); w.has_value()) {
                    pending_backend.weight = *w;
                }
            } else if (k == "t") {
                if (auto bv = parse_bool_field(v, "backend.t", line_no); bv.has_value()) {
                    pending_backend.t = *bv;
                }
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown backend key: " + k);
            }
            continue;
        }

        if (t.find(':') == std::string::npos) {
            append_error(errors, "line " + std::to_string(line_no) + ": expected key: value format");
            continue;
        }

        const std::string key = trim(t.substr(0, t.find(':')));
        const std::string value = trim(t.substr(t.find(':') + 1));

        if (current_section == "listen") {
            if (key == "host") {
                cfg.listen.host = value;
            } else if (key == "port") {
                if (auto pv = parse_int_field(value, "listen.port", line_no); pv.has_value()) {
                    cfg.listen.port = static_cast<unsigned short>(*pv);
                }
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown listen key: " + key);
            }
        } else if (current_section == "metrics") {
            if (key == "host") {
                cfg.metrics.host = value;
            } else if (key == "port") {
                if (auto pv = parse_int_field(value, "metrics.port", line_no); pv.has_value()) {
                    cfg.metrics.port = static_cast<unsigned short>(*pv);
                }
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown metrics key: " + key);
            }
        } else if (current_section == "shutdown") {
            if (key == "drain_timeout_seconds") {
                if (auto v = parse_int_field(value, "shutdown.drain_timeout_seconds", line_no); v.has_value()) {
                    cfg.shutdown.drain_timeout_seconds = *v;
                }
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown shutdown key: " + key);
            }
        } else if (current_section == "timeouts") {
            if (key == "connect_timeout_seconds") {
                if (auto v = parse_int_field(value, "timeouts.connect_timeout_seconds", line_no); v.has_value()) {
                    cfg.timeouts.connect_timeout = std::chrono::seconds(*v);
                }
            } else if (key == "read_timeout_seconds") {
                if (auto v = parse_int_field(value, "timeouts.read_timeout_seconds", line_no); v.has_value()) {
                    cfg.timeouts.read_timeout = std::chrono::seconds(*v);
                }
            } else if (key == "write_timeout_seconds") {
                if (auto v = parse_int_field(value, "timeouts.write_timeout_seconds", line_no); v.has_value()) {
                    cfg.timeouts.write_timeout = std::chrono::seconds(*v);
                }
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown timeouts key: " + key);
            }
        } else if (current_section == "circuit_breaker") {
            if (key == "failure_threshold") {
                if (auto v = parse_int_field(value, "circuit_breaker.failure_threshold", line_no); v.has_value()) {
                    cfg.circuit_breaker.failure_threshold = *v;
                }
            } else if (key == "open_for_seconds") {
                if (auto v = parse_int_field(value, "circuit_breaker.open_for_seconds", line_no); v.has_value()) {
                    cfg.circuit_breaker.open_for = std::chrono::seconds(*v);
                }
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown circuit_breaker key: " + key);
            }
        } else if (current_section == "sticky") {
            if (key == "enabled") {
                if (auto bv = parse_bool_field(value, "sticky.enabled", line_no); bv.has_value()) {
                    cfg.sticky.enabled = *bv;
                }
            } else if (key == "header") {
                cfg.sticky.header = value;
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown sticky key: " + key);
            }
        } else if (current_section == "tls") {
            if (key == "enabled") {
                if (auto bv = parse_bool_field(value, "tls.enabled", line_no); bv.has_value()) {
                    cfg.tls.enabled = *bv;
                }
            } else if (key == "cert_file") {
                cfg.tls.cert_file = value;
            } else if (key == "key_file") {
                cfg.tls.key_file = value;
            } else {
                append_error(errors, "line " + std::to_string(line_no) + ": unknown tls key: " + key);
            }
        } else {
            append_error(errors, "line " + std::to_string(line_no) + ": unknown section: " + current_section);
        }
    }

    if (current_section == "backends") {
        flush_pending_backend();
    }

    if (cfg.backends.empty()) {
        append_error(errors, "missing or empty backends section");
    }

    if (!errors.empty()) {
        std::ostringstream out;
        out << "Invalid YAML config:";
        for (const auto& e : errors) {
            out << "\n - " << e;
        }
        throw std::runtime_error(out.str());
    }
}

}  // namespace

AppConfig load_config_file(const std::string& file_path) {
    AppConfig cfg;
    const std::string text = read_text_file(file_path);
    const std::string lower = to_lower(file_path);

    if (lower.size() >= 5 && lower.substr(lower.size() - 5) == ".json") {
        parse_json_config(text, cfg);
    } else if ((lower.size() >= 5 && lower.substr(lower.size() - 5) == ".yaml") ||
               (lower.size() >= 4 && lower.substr(lower.size() - 4) == ".yml")) {
        parse_yaml_config(text, cfg);
    } else {
        throw std::runtime_error("Unsupported config format (use .json, .yaml, or .yml): " + file_path);
    }

    validate_runtime_config(cfg);

    return cfg;
}

}  // namespace l4lb
