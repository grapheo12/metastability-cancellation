#pragma once

// Source: abstraction/ingress/load_balancer/design.md (load_balancer v0.37.0)
// validation/envoy-god (cancellation testbed): the OracleFilter's per-host state. A ScenarioMirror replays a server's
// ServiceScenario (abstraction/server/service_scenario/design.md) on a clock armed at the Ingress's first send to it,
// with the same seed and stream, so its MarkovSchedule draws are the server's. Pure logic: times are passed in.

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "absl/synchronization/mutex.h"
#include "absl/types/optional.h"

namespace Envoy {
namespace Extensions {
namespace LoadBalancingPolicies {
namespace PeakEwma {

constexpr uint32_t kStreamServerScenario = 7; // STREAM_SERVER_SCENARIO

// SplitMix64 finalizer and SeedDerivation, as abstraction/sampling/design.md (v0.4.0) defines them, modulo 2^64.
uint64_t mix64(uint64_t z);
uint64_t deriveSeed(uint64_t base_seed, uint32_t kind, uint32_t index);

// xoshiro256** seeded from a SplitMix64 sequence (abstraction/sampling/design.md#generator).
class Xoshiro256ss {
public:
  explicit Xoshiro256ss(uint64_t seed);
  uint64_t next();
  double nextUnit(); // (next() >> 11) * 2^-53, in [0, 1)

private:
  uint64_t s_[4];
};

// One state of a ServiceScenario: a constant service time, or a stall.
struct ScenarioStateSpec {
  std::string name;
  uint64_t service_us{0};
  bool stall{false};
};

// A ServiceScenario as the server builds it: states by index, and either a schedule or a Markov chain. Markov rows
// hold their targets in bytewise name order.
struct ScenarioSpec {
  std::vector<ScenarioStateSpec> states;
  std::vector<std::pair<uint64_t, size_t>> schedule; // (at_ns, state); empty for a MarkovSchedule
  bool markov{false};
  size_t initial{0};
  uint64_t step_ns{0};
  std::vector<std::vector<std::pair<size_t, double>>> rows; // per from-state: (to, p), names in bytewise order
  uint32_t stream{0};
};

// ScenarioMirror (abstraction/ingress/load_balancer/design.md#scenariomirror). Not thread-safe: its owner locks.
class ScenarioMirror {
public:
  ScenarioMirror(ScenarioSpec spec, uint64_t seed);
  void arm(int64_t now_ns);
  bool armed() const { return armed_at_ns_.has_value(); }
  // mirror_state: the state at now_ns (the first state while unarmed or before the arm time).
  const ScenarioStateSpec& stateAt(int64_t now_ns);

private:
  void markovAdvance(uint64_t k);
  ScenarioSpec spec_;
  Xoshiro256ss rng_;
  absl::optional<int64_t> armed_at_ns_;
  uint64_t k_{0};                                     // MarkovSchedule: steps drawn so far
  size_t cur_{0};                                     // its state at step k_
  std::vector<std::pair<uint64_t, size_t>> changes_; // (t_ns, state): the chain's state changes, from 0
};

// The OracleFilter's view of one host, kept in its PendingRequests; one mutex.
class OracleHost {
public:
  static constexpr double kInfinity = std::numeric_limits<double>::infinity();
  void init(size_t index, uint32_t worker_count, ScenarioSpec spec, uint64_t seed, uint32_t gate = 1,
            double pace = 1.0);
  bool initialized() const;
  size_t index() const;
  // oracle_eligible: not stalled, inflight < gate x k (OracleGate), and no send in the last
  // floor(service_ns / (pace x k)) (OraclePace).
  bool eligible(int64_t now_ns);
  // oracle_estimate in seconds (+infinity while stalled).
  double estimate(int64_t now_ns);
  // service_ns of the current state (+infinity while stalled), for OracleHopeless.
  double serviceNsAt(int64_t now_ns);
  // The pick: arms the mirror on the first one, inflight + 1, last_send = now.
  void commit(int64_t now_ns);
  // oracle_on_end: inflight - 1, never below 0.
  void end();
  uint32_t inflight() const;
  uint32_t workerCount() const;

private:
  static double serviceNs(const ScenarioStateSpec& s);
  mutable absl::Mutex mu_;
  absl::optional<ScenarioMirror> mirror_ ABSL_GUARDED_BY(mu_);
  size_t index_ ABSL_GUARDED_BY(mu_){0};
  uint32_t k_ ABSL_GUARDED_BY(mu_){1};
  uint32_t gate_ ABSL_GUARDED_BY(mu_){1};
  double pace_ ABSL_GUARDED_BY(mu_){1.0};
  uint32_t inflight_ ABSL_GUARDED_BY(mu_){0};
  absl::optional<int64_t> last_send_ns_ ABSL_GUARDED_BY(mu_);
};

} // namespace PeakEwma
} // namespace LoadBalancingPolicies
} // namespace Extensions
} // namespace Envoy
