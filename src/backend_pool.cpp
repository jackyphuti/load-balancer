#include "backend_pool.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace l4lb {

BackendPool::BackendPool(std::vector<BackendConfig> backends, CircuitBreakerConfig cb_cfg) : cb_cfg_(cb_cfg) {
    replace_backends(std::move(backends));
}

void BackendPool::replace_backends(std::vector<BackendConfig> backends) {
    std::lock_guard<std::mutex> lock(mtx_);

    backends_.clear();
    weighted_ring_.clear();
    sticky_map_.clear();
    next_ring_index_ = 0;

    backends_.reserve(backends.size());

    for (std::size_t i = 0; i < backends.size(); ++i) {
        auto state = std::make_shared<BackendState>();
        std::ostringstream name;
        name << "backend-" << i;
        state->name = name.str();
        state->endpoint = backends[i].endpoint;
        state->weight = std::max(1, backends[i].weight);
        state->t = backends[i].t;
        state->healthy.store(true);
        backends_.push_back(std::move(state));

        for (int j = 0; j < backends_.back()->weight; ++j) {
            weighted_ring_.push_back(i);
        }
    }
}

long long BackendPool::now_ms() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

bool BackendPool::is_selectable(const std::shared_ptr<BackendState>& backend) {
    if (!backend->healthy.load()) {
        return false;
    }

    if (!backend->circuit_open.load()) {
        return true;
    }

    const long long now = now_ms();
    const long long open_until = backend->open_until_ms.load();
    if (now >= open_until) {
        backend->circuit_open.store(false);
        backend->consecutive_failures.store(0);
        return backend->healthy.load();
    }

    return false;
}

std::optional<std::shared_ptr<BackendState>> BackendPool::select_weighted_round_robin_healthy() {
    std::lock_guard<std::mutex> lock(mtx_);

    if (backends_.empty() || weighted_ring_.empty()) {
        return std::nullopt;
    }

    const std::size_t n = weighted_ring_.size();
    for (std::size_t checked = 0; checked < n; ++checked) {
        const std::size_t ring_idx = (next_ring_index_ + checked) % n;
        const std::size_t backend_idx = weighted_ring_[ring_idx];

        if (is_selectable(backends_[backend_idx])) {
            next_ring_index_ = (ring_idx + 1) % n;
            return backends_[backend_idx];
        }
    }

    return std::nullopt;
}

std::optional<std::shared_ptr<BackendState>> BackendPool::select_backend(const std::optional<std::string>& sticky_key) {
    std::lock_guard<std::mutex> lock(mtx_);

    if (backends_.empty() || weighted_ring_.empty()) {
        return std::nullopt;
    }

    if (sticky_key.has_value() && !sticky_key->empty()) {
        auto it = sticky_map_.find(*sticky_key);
        if (it != sticky_map_.end()) {
            const std::size_t sticky_idx = it->second;
            if (sticky_idx < backends_.size() && is_selectable(backends_[sticky_idx])) {
                return backends_[sticky_idx];
            }
        }
    }

    const std::size_t n = weighted_ring_.size();
    for (std::size_t checked = 0; checked < n; ++checked) {
        const std::size_t ring_idx = (next_ring_index_ + checked) % n;
        const std::size_t backend_idx = weighted_ring_[ring_idx];

        if (is_selectable(backends_[backend_idx])) {
            next_ring_index_ = (ring_idx + 1) % n;
            if (sticky_key.has_value() && !sticky_key->empty()) {
                sticky_map_[*sticky_key] = backend_idx;
            }
            return backends_[backend_idx];
        }
    }

    return std::nullopt;
}

void BackendPool::mark_backend_success(const std::shared_ptr<BackendState>& backend) {
    if (!backend) {
        return;
    }

    backend->healthy.store(true);
    backend->consecutive_failures.store(0);
    backend->circuit_open.store(false);
    backend->open_until_ms.store(0);
}

void BackendPool::mark_backend_failure(const std::shared_ptr<BackendState>& backend) {
    if (!backend) {
        return;
    }

    backend->healthy.store(false);
    const int failures = backend->consecutive_failures.fetch_add(1) + 1;
    if (failures >= cb_cfg_.failure_threshold) {
        backend->circuit_open.store(true);
        backend->open_until_ms.store(now_ms() + std::chrono::duration_cast<std::chrono::milliseconds>(cb_cfg_.open_for).count());
    }
}

const std::vector<std::shared_ptr<BackendState>>& BackendPool::all() const {
    return backends_;
}

std::vector<BackendSnapshot> BackendPool::snapshot() const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::vector<BackendSnapshot> out;
    out.reserve(backends_.size());

    for (const auto& backend : backends_) {
        BackendSnapshot snap;
        snap.name = backend->name;
        snap.host = backend->endpoint.address().to_string();
        snap.port = backend->endpoint.port();
        snap.weight = backend->weight;
        snap.t = backend->t;
        snap.healthy = backend->healthy.load();
        snap.circuit_open = backend->circuit_open.load();
        snap.consecutive_failures = backend->consecutive_failures.load();
        out.push_back(std::move(snap));
    }

    return out;
}

}  // namespace l4lb
