#pragma once

// impl/envoy (cancellation testbed): Peak EWMA with a deadline filter over every host and a FIFO wait queue,
// the testbed's DeadlineFilter and FilterWaitQueue (abstraction/ingress/load_balancer/design.md#deadlinefilter,
// #filterwaitqueue) with Peak EWMA's cost as the per-host test:
//
//   reject host h  iff  provisional_rtt_ms(h) * 1e6 > remaining_ns                         (binary64)
//   choose the kept host with the lowest Peak EWMA cost, ewma_rtt_ms * (rq_active + 1); ties at random
//
// ProvisionalCurrentRTT treats h's pending requests as if they were all answered now. With the time-based alpha
// only the first of several simultaneous samples gets weight, so it is the oldest pending request's latency:
//   provisional_rtt_ms(h) = ewma_rtt_ms(h)                              if nothing is pending at h
//                         = (1 - a) * ewma_rtt_ms(h) + a * L            otherwise (= L if h has no RTT sample yet)
//   L = (now - start of h's oldest pending request) / 1e6 ms,  a = 1 - e^(-max(now - last sample, 0) / tau)
// A host with no RTT sample and nothing pending is kept. The real EWMA is never changed by provisional values.
// Worked example (tau = 10 s, EWMA 400 ms, last sample and oldest pending both at the stall, t s ago):
//   t =  5 s: a = 0.3935, L =  5000 ms -> 0.6065 * 400 + 0.3935 *  5000 =  2210 ms
//   t = 10 s: a = 0.6321, L = 10000 ms -> 0.3679 * 400 + 0.6321 * 10000 =  6468 ms
//   t = 15 s: a = 0.7769, L = 15000 ms -> 0.2231 * 400 + 0.7769 * 15000 = 11743 ms
//   t = 20 s: a = 0.8647, L = 20000 ms -> 0.1353 * 400 + 0.8647 * 20000 = 17348 ms
// (Earlier versions: reject h iff ewma_rtt_ms(h) * 1e6 > remaining_ns; before that, keep h iff
// ewma_rtt_ms(h) * (rq_active(h) + 1) * 1e6 <= remaining_ns.)
//
// Pending requests: when this balancer hands a host to a request it records (host, now) in the host's
// PendingRequests (shared by all workers) and in the request's stream-info filter state (PendingRegistration); the
// registration removes its entries when the downstream stream ends (answered, cancelled or reset).
//
// A request without the deadline header is not filtered (lowest cost over all healthy hosts) and never waits.
// A request with it is sent at once if this worker's queue is empty and a host is kept; otherwise it joins the
// queue (FIFO) and the router waits (asynchronous host selection). Every queue_tick the worker re-checks its
// queue oldest first: a request whose deadline has passed fails (no host: 503 "no healthy upstream"), one that
// now fits is sent, the others stay. One balancer, hence one queue, per worker thread.
//
// LB retries (the router's attempts after the first, e.g. a hedge on per-try timeout) are picked like the Go
// Ingress's LbRetry picks (abstraction/ingress/frontend/design.md#lbretryloop): at once, even if first attempts are
// waiting (they never join the FIFO); if no host is kept the retry is refused and simply re-checked at every scan,
// while the request's earlier attempt keeps running. A refused retry is never dropped (that would fail the whole
// request); it ends when it is sent or when the request ends (the router cancels its handle).

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "envoy/event/dispatcher.h"
#include "envoy/event/timer.h"
#include "envoy/http/header_map.h"
#include "envoy/stream_info/filter_state.h"
#include "envoy/upstream/load_balancer.h"
#include "envoy/upstream/upstream.h"

#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "absl/types/optional.h"
#include "contrib/envoy/extensions/load_balancing_policies/peak_ewma_deadline/v3alpha/peak_ewma_deadline.pb.h"
#include "contrib/peak_ewma/load_balancing_policies/source/peak_ewma_lb.h"
#include "contrib/peak_ewma/load_balancing_policies/source/bbr.h"
#include "contrib/peak_ewma/load_balancing_policies/source/oracle.h"
#include "contrib/peak_ewma/load_balancing_policies/source/token_bucket.h"

namespace Envoy {
namespace Extensions {
namespace LoadBalancingPolicies {
namespace PeakEwma {

using DeadlineConfig =
    envoy::extensions::load_balancing_policies::peak_ewma_deadline::v3alpha::PeakEwmaDeadline;
using OracleConfig = envoy::extensions::load_balancing_policies::peak_ewma_deadline::v3alpha::Oracle;

constexpr int64_t kDefaultQueueTickMilliseconds = 10;             // FILTER_QUEUE_TICK_MS
constexpr absl::string_view kDefaultDeadlineHeader = "x-request-deadline"; // decimal Unix ns
constexpr absl::string_view kDroppedDetails = "deadline_filter_dropped";
constexpr absl::string_view kPendingFilterStateKey = "envoy.testbed.peak_ewma_deadline.pending";

// HostRtprop: a host's minimum answered-attempt latency, replaced when lower or after 10 s (BBR's RTprop rule
// without PROBE_RTT); the HopelessDrop's RTprop outside the BbrFilter. Beside it, under the same lock, the
// CleanRtprop: the same rule over CleanSamples only, read as none once older than 10 s (queue_rtprop_probe).
class HostRtprop {
public:
  static constexpr int64_t kWindowNs = 10'000'000'000; // HOST_RTPROP_WINDOW_NS
  // attempt_answered: clean is the attempt's CleanSample flag (queue_on_send).
  void sample(int64_t latency_ns, int64_t now_ns, bool clean);
  absl::optional<int64_t> value() const;
  // clean_rtprop: none when no CleanSample was taken or the smallest is older than kWindowNs.
  absl::optional<int64_t> cleanValue(int64_t now_ns) const;

private:
  mutable absl::Mutex mu_;
  absl::optional<int64_t> min_rtt_ns_ ABSL_GUARDED_BY(mu_);
  int64_t stamp_ns_ ABSL_GUARDED_BY(mu_){0};
  absl::optional<int64_t> clean_min_rtt_ns_ ABSL_GUARDED_BY(mu_);
  int64_t clean_stamp_ns_ ABSL_GUARDED_BY(mu_){0};
};

// What queue_on_send returns for an attempt.
struct QueueSendTag {
  uint64_t prior_delivered{0};
  bool clean{false}; // CleanSample: counted in n, n <= k (or k unknown)
};

// QueueRtpropFilter: a host's rounds (counted as in BBR's update_bw, on every answer) and the windowed max over
// QUEUE_WINDOW_ROUNDS rounds of its QueueWaves max(0, n - k) / k; n is this Ingress's attempts in progress at the
// host, counted here from the testbed_bbr upstream filter's hooks, k the WorkerCount of the answers.
class QueueRound {
public:
  static constexpr uint64_t kWindowRounds = 10; // QUEUE_WINDOW_ROUNDS
  // queue_on_send: the attempt now counts in n; returns its prior_delivered and CleanSample flag.
  QueueSendTag onSend();
  // queue_on_answer: the attempt left n; worker_count is the answer's WorkerCount, if any.
  void onAnswer(uint64_t prior_delivered, absl::optional<uint32_t> worker_count);
  // An attempt that ended without an answer: it leaves n, nothing else (only answers advance delivered).
  void onEnd();
  absl::optional<uint32_t> workerCount() const;
  double qMax() const; // q_max.value()
  uint64_t round() const;
  uint64_t inflight() const;

private:
  void sampleLocked() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mu_);
  mutable absl::Mutex mu_;
  uint64_t inflight_ ABSL_GUARDED_BY(mu_){0};
  uint64_t delivered_ ABSL_GUARDED_BY(mu_){0};
  uint64_t next_round_delivered_ ABSL_GUARDED_BY(mu_){0};
  uint64_t round_ ABSL_GUARDED_BY(mu_){0};
  BbrMinMax q_max_ ABSL_GUARDED_BY(mu_);
  absl::optional<uint32_t> k_ ABSL_GUARDED_BY(mu_);
};

// queue_rtprop_keep: true if not (margin * (q_max + 1) * rtprop_ns > remaining_ns); a request without a deadline is
// kept, a late one is not, and a host without an RTprop or a WorkerCount is kept (unmeasured).
bool queueRtpropKeep(double margin, double q_max, absl::optional<int64_t> rtprop_ns,
                     absl::optional<uint32_t> worker_count, absl::optional<int64_t> remaining_ns);

// queue_probe_keep: as queueRtpropKeep with the CleanRtprop, but a host whose attempts in progress are fewer than
// its WorkerCount is kept (QueueProbe), and a host without a CleanRtprop is kept (unmeasured).
bool queueProbeKeep(double margin, double q_max, absl::optional<int64_t> clean_rtprop_ns,
                    absl::optional<uint32_t> worker_count, uint64_t inflight,
                    absl::optional<int64_t> remaining_ns);

// WorkerCount (abstraction/protocol/design.md#workercount): the x-worker-threads value, or none if it is not a
// decimal integer in 1 ..= 2^32 - 1 without sign or leading zeros (never an error).
absl::optional<uint32_t> parseWorkerCount(absl::string_view value);

// Start times (monotonic ns) of the requests pending at one host, shared by all workers' balancers.
struct PendingRequests : public Upstream::HostLbPolicyData {
  bool receivesOrcaLoadReport() const override { return false; }
  void add(int64_t start_ns);
  void remove(int64_t start_ns);
  absl::optional<int64_t> oldest() const;
  // FilterProbe's LastSentTime: monotonic ns of the last request handed to this host (0: never).
  void markSent(int64_t now_ns) { last_sent_ns_.store(now_ns, std::memory_order_relaxed); }
  int64_t lastSent() const { return last_sent_ns_.load(std::memory_order_relaxed); }
  // ProbeSample: monotonic ns a probe was sent to this host (0: none). takeProbeAnswer(t) is true for the first
  // sample at t >= that time and clears the mark (compare-and-swap: exactly one caller sees true).
  void markProbe(int64_t now_ns) { probe_sent_ns_.store(now_ns, std::memory_order_relaxed); }
  bool takeProbeAnswer(int64_t t_ns);
  // TokenBucketFilter: this host's TokenBucket (initialized by the balancer when lb_filter = token_bucket).
  TokenBucket& tokenBucket() { return token_bucket_; }
  // BbrFilter: this host's BbrState (initialized by the balancer when lb_filter = bbr).
  BbrState& bbr() { return bbr_; }
  // HopelessDrop: this host's HostRtprop (fed by the testbed_bbr upstream filter).
  HostRtprop& hostRtprop() { return host_rtprop_; }
  // QueueRtpropFilter: this host's QueueRound (fed by the testbed_bbr upstream filter).
  QueueRound& queueRound() { return queue_round_; }
  // OracleFilter: this host's ScenarioMirror and attempt counts (initialized when lb_filter = oracle).
  OracleHost& oracle() { return oracle_; }

private:
  mutable absl::Mutex mu_;
  std::multiset<int64_t> starts_ ABSL_GUARDED_BY(mu_);
  std::atomic<int64_t> last_sent_ns_{0};
  std::atomic<int64_t> probe_sent_ns_{0};
  TokenBucket token_bucket_;
  BbrState bbr_;
  HostRtprop host_rtprop_;
  QueueRound queue_round_;
  OracleHost oracle_;
};

// A request's pending entries (one per host handed to it, retries included); removed from the hosts'
// PendingRequests when the request's stream info (and so its filter state) is destroyed.
class PendingRegistration : public StreamInfo::FilterState::Object {
public:
  ~PendingRegistration() override;
  void add(Upstream::HostConstSharedPtr host, int64_t start_ns);

private:
  std::vector<std::pair<Upstream::HostConstSharedPtr, int64_t>> entries_;
};

class PeakEwmaDeadlineLoadBalancer : public PeakEwmaLoadBalancer {
public:
  PeakEwmaDeadlineLoadBalancer(const Upstream::PrioritySet& priority_set,
                               const Upstream::PrioritySet* local_priority_set,
                               Upstream::ClusterLbStats& stats, Runtime::Loader& runtime,
                               Random::RandomGenerator& random, uint32_t healthy_panic_threshold,
                               const Upstream::ClusterInfo& cluster_info, TimeSource& time_source,
                               const DeadlineConfig& config);

  // ProbeSample: a probe's answer is folded into the PeakEwmaRtt with weight 1.
  bool fullWeightSample(const Upstream::HostConstSharedPtr& host, uint64_t timestamp_ns) override;
  Upstream::HostSelectionResponse chooseHost(Upstream::LoadBalancerContext* context) override;

  // One FilterWaitQueue re-check; run by this worker's timer every queue_tick (public for tests).
  void scan();
  size_t queueLength() const { return queue_.size(); }
  size_t retryWaiters() const { return retry_waiters_.size(); }
  size_t oracleQueueLength() const { return oracle_queue_.size() + oracle_window_q_.size(); }

private:
  struct Entry {
    Upstream::LoadBalancerContext* context; // the router; never touched once *gone is true
    int64_t deadline_unix_ns;
    int64_t queued_unix_ns;
    std::shared_ptr<bool> gone; // set by the handle's cancel(): the stream ended while waiting
    uint64_t refused{0};        // refused LB retries: picks refused so far (the first one included)
    bool retry{false};          // OracleQueue: an LbRetry (never failed, skipped as head once late)
  };

  // The router's handle on a waiting request. cancel() only marks the entry; the next scan removes it.
  class Handle : public Upstream::AsyncHostSelectionHandle {
  public:
    explicit Handle(std::shared_ptr<bool> gone) : gone_(std::move(gone)) {}
    void cancel() override { *gone_ = true; }

  private:
    std::shared_ptr<bool> gone_;
  };

  // Attaches PendingRequests to hosts that do not have it yet.
  // With token parameters, also initializes each host's TokenBucket (once per host) at now_mono_ns; with a BBR
  // initial cwnd, each host's BbrState.
  // With an Oracle config, each host whose address is one of its servers gets that server's OracleHost.
  static void addPendingDataToHosts(const Upstream::HostVector& hosts,
                                    const absl::optional<TokenParams>& token_params,
                                    absl::optional<uint32_t> bbr_init_cwnd, int64_t now_mono_ns,
                                    const absl::optional<OracleConfig>& oracle);
  // Records that host was handed to the request (its pending entry, until the request's stream ends).
  void registerPending(Upstream::LoadBalancerContext* context, const Upstream::HostConstSharedPtr& host);
  int64_t monoNowNs() const;
  // ProvisionalCurrentRTT of a host (see the top of this file); has_pending tells whether anything is pending.
  double provisionalRtt(const Upstream::HostConstSharedPtr& host, int64_t now_mono_ns, bool& has_pending);
  // True for the router's attempts after the first (stream info attempt count > 1).
  static bool isRetry(Upstream::LoadBalancerContext* context);
  // Creates this worker's scan timer on first use; false if the context has no downstream connection.
  bool ensureTimer(Upstream::LoadBalancerContext* context);
  // The request's RequestDeadline from the deadline header, or none (absent or not a decimal integer).
  absl::optional<int64_t> deadlineOf(Upstream::LoadBalancerContext* context) const;
  int64_t nowUnixNs() const;
  // One decision over every healthy host: with remaining_ns, the filtered lowest-cost host or nullptr if none is
  // kept; without, the lowest-cost host. kind names the decision in the trace (admit, rescan, nofilter).
  // context: hosts it asks to avoid (retry host predicates, e.g. previous_hosts) are not kept, unless all are.
  Upstream::HostConstSharedPtr decide(absl::optional<int64_t> remaining_ns, const char* kind,
                                      Upstream::LoadBalancerContext* context);
  // HopelessDrop (hopeless_drop set): remaining_ns is below the RTprop of every healthy host (BBR's with bbr, else
  // the HostRtprop); false if any is unmeasured or the switch is off.
  bool hopeless(int64_t remaining_ns) const;
  // FilterProbe's coin for a refused host (false when off or something is pending at it).
  bool probeCoin(const Upstream::HostConstSharedPtr& host, int64_t now_mono, bool has_pending);
  Upstream::HostSelectionResponse enqueue(Upstream::LoadBalancerContext* context, int64_t deadline_unix_ns);
  Upstream::HostSelectionResponse waitAsRetry(Upstream::LoadBalancerContext* context, int64_t deadline_unix_ns);
  // OracleFilter (abstraction/ingress/load_balancer/design.md#oraclefilter): admission, oracle_try, the pick.
  Upstream::HostSelectionResponse oracleChoose(Upstream::LoadBalancerContext* context);
  void oracleTry();
  // A head waits: a first attempt, or an LbRetry neither late nor bypassed (RetryBypass).
  bool oracleHasHead(int64_t now_unix_ns);
  // OracleLdf: ldf_refill, moving section 2's oldest entries into the LdfWindow while it has room.
  void oracleRefill();
  // OracleHopeless: with hopeless_drop, remaining_ns is below the least current service time of the hosts not stalled.
  bool oracleHopeless(int64_t remaining_ns);
  // pick(e); with commit, inflight and last send are taken on the chosen host and the pick is traced.
  Upstream::HostConstSharedPtr oraclePick(Upstream::LoadBalancerContext* context, int64_t remaining_ns,
                                          bool commit = true);

  const Http::LowerCaseString deadline_header_;
  const std::chrono::milliseconds queue_tick_;
  const double filter_margin_; // FilterMargin gamma >= 1 (abstraction/ingress/load_balancer/design.md#peakewmadeadline)
  const double probe_tau_ms_;  // FilterProbe tau in ms; 0: off (abstraction/ingress/load_balancer/design.md#filterprobe)
  // TokenBucketFilter parameters; set iff the config has token_bucket (lb_filter = token_bucket).
  const absl::optional<TokenParams> token_params_;
  // BbrFilter initial cwnd; set iff the config has bbr (lb_filter = bbr).
  const absl::optional<uint32_t> bbr_init_cwnd_;
  const bool hopeless_drop_; // HopelessDrop switch (lb_hopeless_drop)
  const bool queue_rtprop_;  // QueueRtpropFilter (lb_filter = queue_rtprop or queue_rtprop_probe)
  const bool queue_probe_;   // QueueProbe and CleanRtprop (lb_filter = queue_rtprop_probe)
  const absl::optional<OracleConfig> oracle_; // OracleFilter (lb_filter = oracle)
  const bool oracle_edf_;                     // OracleEdf (lb_oracle_queue = edf or edf_fit)
  const bool oracle_edf_fit_;                 // OracleEdfFit (lb_oracle_queue = edf_fit): never stall on the head
  std::list<Entry> oracle_queue_; // OracleQueue: first attempts and LbRetries, FIFO (section 2 under ldf)
  // OracleLdf (lb_oracle_queue = ldf): section 1, the LdfWindow, of at most oracle_window_ entries.
  const bool oracle_ldf_;
  const size_t oracle_window_; // C = the sum of the Oracle servers' worker counts
  std::list<Entry> oracle_window_q_;
  std::list<Entry> queue_;         // first attempts waiting (FilterWaitQueue, FIFO)
  std::list<Entry> retry_waiters_; // refused LB retries, re-checked every scan, never dropped
  Event::TimerPtr timer_; // created on the first enqueue, on this worker's dispatcher
  uint64_t next_decision_{0};
  ::Envoy::Common::CallbackHandlePtr pending_update_cb_; // attaches PendingRequests to hosts added later
};

} // namespace PeakEwma
} // namespace LoadBalancingPolicies
} // namespace Extensions
} // namespace Envoy
