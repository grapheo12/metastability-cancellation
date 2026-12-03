// Source: abstraction/ingress/load_balancer/design.md (load_balancer v0.39.0)
#include "contrib/peak_ewma/load_balancing_policies/source/oracle.h"

#include <algorithm>
#include <cmath>

namespace Envoy {
namespace Extensions {
namespace LoadBalancingPolicies {
namespace PeakEwma {

namespace {
constexpr uint64_t kGolden = 0x9E3779B97F4A7C15ULL;

uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

uint64_t splitmixNext(uint64_t& state) {
  state += kGolden;
  return mix64(state);
}
} // namespace

// Design: abstraction/ingress/load_balancer/design.md#scenariomirror
uint64_t mix64(uint64_t z) {
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}

uint64_t deriveSeed(uint64_t base_seed, uint32_t kind, uint32_t index) {
  const uint64_t tag = (static_cast<uint64_t>(kind) << 32) | static_cast<uint64_t>(index);
  return mix64(base_seed ^ mix64(tag + kGolden));
}

Xoshiro256ss::Xoshiro256ss(uint64_t seed) {
  uint64_t sm = seed;
  for (uint64_t& w : s_) {
    w = splitmixNext(sm);
  }
}

uint64_t Xoshiro256ss::next() {
  const uint64_t result = rotl(s_[1] * 5, 7) * 9;
  const uint64_t t = s_[1] << 17;
  s_[2] ^= s_[0];
  s_[3] ^= s_[1];
  s_[1] ^= s_[2];
  s_[0] ^= s_[3];
  s_[2] ^= t;
  s_[3] = rotl(s_[3], 45);
  return result;
}

double Xoshiro256ss::nextUnit() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }

ScenarioMirror::ScenarioMirror(ScenarioSpec spec, uint64_t seed)
    : spec_(std::move(spec)), rng_(deriveSeed(seed, kStreamServerScenario, spec_.stream)) {
  if (spec_.markov) {
    cur_ = spec_.initial;
    changes_.emplace_back(0, cur_);
  }
}

// Design: abstraction/ingress/load_balancer/design.md#scenariomirror
void ScenarioMirror::arm(int64_t now_ns) { armed_at_ns_ = now_ns; }

// Design: abstraction/ingress/load_balancer/design.md#scenariomirror
const ScenarioStateSpec& ScenarioMirror::stateAt(int64_t now_ns) {
  const uint64_t t = (!armed_at_ns_.has_value() || now_ns < *armed_at_ns_)
                         ? 0
                         : static_cast<uint64_t>(now_ns - *armed_at_ns_);
  const std::vector<std::pair<uint64_t, size_t>>* list = &spec_.schedule;
  if (spec_.markov) {
    const uint64_t k = t / spec_.step_ns;
    if (k > k_) {
      markovAdvance(k);
    }
    list = &changes_;
  }
  // The last entry at or before t (the first entry is at 0).
  auto it = std::upper_bound(list->begin(), list->end(), t,
                             [](uint64_t v, const std::pair<uint64_t, size_t>& e) { return v < e.first; });
  return spec_.states[std::prev(it)->second];
}

// MarkovSchedule: one draw per step, targets in bytewise name order, the last target with p > 0 on rounding.
void ScenarioMirror::markovAdvance(uint64_t k) {
  while (k_ < k) {
    const double u = rng_.nextUnit();
    const auto& row = spec_.rows[cur_];
    double c = 0.0;
    absl::optional<size_t> next;
    for (const auto& [to, p] : row) {
      c = c + p;
      if (u < c) {
        next = to;
        break;
      }
    }
    if (!next.has_value()) {
      for (auto it = row.rbegin(); it != row.rend(); ++it) {
        if (it->second > 0.0) {
          next = it->first;
          break;
        }
      }
    }
    ++k_;
    const size_t n = next.value_or(cur_);
    if (n != cur_) {
      changes_.emplace_back(k_ * spec_.step_ns, n);
    }
    cur_ = n;
  }
}

void OracleHost::init(size_t index, uint32_t worker_count, ScenarioSpec spec, uint64_t seed, uint32_t gate,
                      double pace) {
  absl::MutexLock lock(&mu_);
  if (mirror_.has_value()) {
    return; // once per host (every worker balancer calls this)
  }
  index_ = index;
  k_ = std::max<uint32_t>(1, worker_count);
  gate_ = std::max<uint32_t>(1, gate);
  pace_ = pace > 0.0 ? pace : 1.0;
  mirror_.emplace(std::move(spec), seed);
}

bool OracleHost::initialized() const {
  absl::MutexLock lock(&mu_);
  return mirror_.has_value();
}

size_t OracleHost::index() const {
  absl::MutexLock lock(&mu_);
  return index_;
}

double OracleHost::serviceNs(const ScenarioStateSpec& s) {
  return s.stall ? kInfinity : static_cast<double>(s.service_us) * 1000.0;
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
bool OracleHost::eligible(int64_t now_ns) {
  absl::MutexLock lock(&mu_);
  if (!mirror_.has_value()) {
    return false;
  }
  const ScenarioStateSpec& st = mirror_->stateAt(now_ns);
  if (st.stall) {
    return false; // stalled: rate 0, no pacing slot ever opens
  }
  if (static_cast<uint64_t>(inflight_) >= static_cast<uint64_t>(gate_) * k_) {
    return false; // gate (OracleGate)
  }
  // OraclePace: 1 / (pace x k x current_service_rate), in binary64, floored to ns.
  const uint64_t gap_ns = static_cast<uint64_t>(
      std::floor(static_cast<double>(st.service_us * 1000) / (pace_ * static_cast<double>(k_))));
  return !last_send_ns_.has_value() || static_cast<uint64_t>(now_ns - *last_send_ns_) >= gap_ns;
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
double OracleHost::estimate(int64_t now_ns) {
  absl::MutexLock lock(&mu_);
  if (!mirror_.has_value()) {
    return kInfinity;
  }
  const double d = serviceNs(mirror_->stateAt(now_ns)); // 1 / current_service_rate
  if (d == kInfinity) {
    return kInfinity;
  }
  if (inflight_ < k_) {
    return d / 1e9;
  }
  const double d2 = serviceNs(mirror_->stateAt(now_ns + static_cast<int64_t>(d))); // the rate after d has passed
  if (d2 == kInfinity) {
    return kInfinity;
  }
  return d / 1e9 + d2 / 1e9;
}

double OracleHost::serviceNsAt(int64_t now_ns) {
  absl::MutexLock lock(&mu_);
  return mirror_.has_value() ? serviceNs(mirror_->stateAt(now_ns)) : kInfinity;
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
void OracleHost::commit(int64_t now_ns) {
  absl::MutexLock lock(&mu_);
  if (mirror_.has_value() && !mirror_->armed()) {
    mirror_->arm(now_ns); // this send is the server's first /ping
  }
  ++inflight_;
  last_send_ns_ = now_ns;
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
void OracleHost::end() {
  absl::MutexLock lock(&mu_);
  inflight_ = inflight_ > 0 ? inflight_ - 1 : 0;
}

uint32_t OracleHost::inflight() const {
  absl::MutexLock lock(&mu_);
  return inflight_;
}

uint32_t OracleHost::workerCount() const {
  absl::MutexLock lock(&mu_);
  return k_;
}

} // namespace PeakEwma
} // namespace LoadBalancingPolicies
} // namespace Extensions
} // namespace Envoy
