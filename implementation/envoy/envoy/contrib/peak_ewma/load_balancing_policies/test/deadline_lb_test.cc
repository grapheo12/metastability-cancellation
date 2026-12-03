// Source: abstraction/ingress/load_balancer/design.md (load_balancer v0.39.0)
// impl/envoy (cancellation testbed): tests of the peak_ewma_deadline load balancer (deadline_lb.h): the deadline
// filter over every host, the lowest-cost choice, and the per-worker FIFO wait queue.

#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "source/common/network/address_impl.h"

#include "test/common/stats/stat_test_utility.h"
#include "test/mocks/common.h"
#include "test/mocks/event/mocks.h"
#include "test/mocks/network/connection.h"
#include "test/mocks/runtime/mocks.h"
#include "test/mocks/stream_info/mocks.h"
#include "test/mocks/upstream/cluster_info.h"
#include "test/mocks/upstream/host.h"
#include "test/mocks/upstream/load_balancer_context.h"
#include "test/mocks/upstream/priority_set.h"
#include "test/test_common/utility.h"

#include "contrib/peak_ewma/load_balancing_policies/source/deadline_lb.h"
#include "contrib/peak_ewma/load_balancing_policies/source/host_data.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

using testing::_;
using testing::NiceMock;
using testing::Return;
using testing::ReturnRef;

namespace Envoy {
namespace Extensions {
namespace LoadBalancingPolicies {
namespace PeakEwma {
namespace {

constexpr int64_t kNowNs = 1'700'000'000'000'000'000;
constexpr int64_t kMs = 1'000'000;

// One request: its router context, headers and (shared) downstream connection.
struct Request {
  NiceMock<Upstream::MockLoadBalancerContext> context;
  Http::TestRequestHeaderMapImpl headers;
  NiceMock<StreamInfo::MockStreamInfo> stream_info; // attempt_count_: 1 first attempt, > 1 an LB retry
};

class PeakEwmaDeadlineTest : public ::testing::Test {
protected:
  void SetUp() override {
    stat_names_ = std::make_unique<Upstream::ClusterLbStatNames>(store_.symbolTable());
    stats_ = std::make_unique<Upstream::ClusterLbStats>(*stat_names_, *store_.rootScope());
    for (int i = 0; i < 2; ++i) {
      auto host = std::make_shared<NiceMock<Upstream::MockHost>>();
      ON_CALL(*host, address())
          .WillByDefault(Return(std::make_shared<Network::Address::Ipv4Instance>(
              "10.0.0." + std::to_string(i + 1), 8080)));
      hosts_.push_back(host);
    }
    host_set_ = priority_set_.getMockHostSet(0);
    host_set_->hosts_ = hosts_;
    host_set_->healthy_hosts_ = hosts_;
    ON_CALL(priority_set_, hostSetsPerPriority()).WillByDefault(ReturnRef(priority_set_.host_sets_));
    ON_CALL(*cluster_info_, statsScope()).WillByDefault(ReturnRef(*store_.rootScope()));
    ON_CALL(time_source_, monotonicTime()).WillByDefault([this]() {
      return MonotonicTime(std::chrono::duration_cast<MonotonicTime::duration>(std::chrono::nanoseconds(mono_ns_)));
    });
    ON_CALL(time_source_, systemTime()).WillByDefault([this]() {
      return SystemTime(std::chrono::duration_cast<SystemTime::duration>(std::chrono::nanoseconds(now_ns_)));
    });
    lb_ = std::make_unique<PeakEwmaDeadlineLoadBalancer>(priority_set_, nullptr, *stats_, runtime_, random_,
                                                         50, *cluster_info_, time_source_, config_);
  }

  // Host i's EWMA RTT (0: no sample), last sampled now, and active requests: cost = ewma_ms * (active + 1).
  void setHost(size_t i, double ewma_ms, uint64_t active) {
    auto data = hosts_[i]->typedLbPolicyData<PeakEwmaHostLbPolicyData>();
    ASSERT_TRUE(data.has_value());
    data->updateEwma(ewma_ms, static_cast<uint64_t>(mono_ns_));
    hosts_[i]->stats().rq_active_.set(active);
  }

  // A request with deadline now + remaining_ns (no header if remaining_ns is nullopt).
  std::unique_ptr<Request> request(absl::optional<int64_t> remaining_ns, uint32_t attempt = 1) {
    auto r = std::make_unique<Request>();
    r->stream_info.attempt_count_ = attempt;
    ON_CALL(r->context, requestStreamInfo()).WillByDefault(Return(&r->stream_info));
    if (remaining_ns.has_value()) {
      r->headers.addCopy(Http::LowerCaseString("x-request-deadline"), std::to_string(now_ns_ + *remaining_ns));
    }
    ON_CALL(r->context, downstreamHeaders()).WillByDefault(Return(&r->headers));
    ON_CALL(r->context, downstreamConnection()).WillByDefault(Return(&connection_));
    return r;
  }

  // The worker's queue timer, created on the first enqueue.
  Event::MockTimer* expectTimer() { return new NiceMock<Event::MockTimer>(&connection_.dispatcher_); }

  Stats::TestUtil::TestStore store_;
  std::unique_ptr<Upstream::ClusterLbStatNames> stat_names_;
  std::unique_ptr<Upstream::ClusterLbStats> stats_;
  std::shared_ptr<NiceMock<Upstream::MockClusterInfo>> cluster_info_{
      std::make_shared<NiceMock<Upstream::MockClusterInfo>>()};
  NiceMock<Upstream::MockPrioritySet> priority_set_;
  Upstream::MockHostSet* host_set_;
  NiceMock<Runtime::MockLoader> runtime_;
  NiceMock<Random::MockRandomGenerator> random_;
  NiceMock<MockTimeSystem> time_source_;
  NiceMock<Network::MockConnection> connection_;
  int64_t now_ns_{kNowNs};
  int64_t mono_ns_{1234567890LL * kMs}; // monotonic clock (RTT sample and pending start times)
  void advance(int64_t ms) {          // both clocks
    now_ns_ += ms * kMs;
    mono_ns_ += ms * kMs;
  }
  Upstream::HostVector hosts_;
  DeadlineConfig config_;
  std::unique_ptr<PeakEwmaDeadlineLoadBalancer> lb_;
};

// FilterMargin gamma = 1.5: the same boundary as RttEqualToTimeLeftPassesOneNanosecondMoreWaits, at gamma x RTT.
class PeakEwmaDeadlineMarginTest : public PeakEwmaDeadlineTest {
protected:
  void SetUp() override {
    config_.set_filter_margin(1.5);
    PeakEwmaDeadlineTest::SetUp();
  }
};

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineMarginTest, MarginScalesTheProvisionalRtt) {
  setHost(0, 1000, 0); // RTT 1000 ms: 1.5 x 1000 ms = 1500 ms
  setHost(1, 8000, 0);
  auto equal = request(1500 * kMs);
  EXPECT_EQ(lb_->chooseHost(&equal->context).host, hosts_[0]); // 1.5e9 is not > 1.5e9: kept
  expectTimer();
  auto tight = request(1500 * kMs - 1);
  auto response = lb_->chooseHost(&tight->context);
  EXPECT_EQ(response.host, nullptr); // 1.5e9 > 1.5e9 - 1: refused everywhere, waits
  EXPECT_EQ(lb_->queueLength(), 1u);
}

// FilterProbe with tau = 4 s.
class PeakEwmaDeadlineProbeTest : public PeakEwmaDeadlineTest {
protected:
  void SetUp() override {
    config_.mutable_probe_tau()->set_seconds(4);
    PeakEwmaDeadlineTest::SetUp();
  }
};

// Design: abstraction/ingress/load_balancer/design.md#filterprobe
TEST_F(PeakEwmaDeadlineTest, ProbeOffRefusedStaysRefused) {
  setHost(0, 8000, 0);
  setHost(1, 8000, 0);
  expectTimer();
  auto r = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, nullptr); // both refused, no probe: waits
}

// Design: abstraction/ingress/load_balancer/design.md#filterprobe
TEST_F(PeakEwmaDeadlineProbeTest, NeverSentHostIsProbedAndTheProbeResetsItsClock) {
  setHost(0, 8000, 0); // cost 8000
  setHost(1, 9000, 0); // cost 9000
  ON_CALL(random_, random()).WillByDefault(Return(0)); // u = 0: heads whenever p > 0
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // both refused, both never sent (p ~ 1): cheaper probed
  auto b = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]); // host 0 just sent (p = 0); host 1 still probed
}

// Design: abstraction/ingress/load_balancer/design.md#filterprobe
TEST_F(PeakEwmaDeadlineProbeTest, CoinFollowsTimeSinceLastSend) {
  setHost(0, 100, 0);
  setHost(1, 200, 0);
  auto warm0 = request(absl::nullopt); // no deadline: never filtered; host 0 is cheaper
  EXPECT_EQ(lb_->chooseHost(&warm0->context).host, hosts_[0]);
  setHost(0, 300, 0);
  auto warm1 = request(absl::nullopt); // now host 1 is cheaper
  EXPECT_EQ(lb_->chooseHost(&warm1->context).host, hosts_[1]);
  warm0.reset(); // both answered: nothing pending, so both may be probed
  warm1.reset();
  ON_CALL(random_, random()).WillByDefault(Return(1ULL << 63)); // u = 0.5
  advance(400);
  setHost(0, 8000, 0);
  setHost(1, 8000, 0);
  expectTimer();
  auto early = request(4000 * kMs, 2); // an LB retry: refused retries wait apart, so the FIFO stays empty
  EXPECT_EQ(lb_->chooseHost(&early->context).host, nullptr); // dt 0.4 s: p = 0.095 < 0.5: tails, waits
  advance(3600);
  setHost(0, 8000, 0);
  setHost(1, 9000, 0);
  auto later = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&later->context).host, hosts_[0]); // dt 4 s: p = 0.632 > 0.5: heads, cheaper
}

// Design: abstraction/ingress/load_balancer/design.md#filterprobe
TEST_F(PeakEwmaDeadlineProbeTest, HostWithSomethingPendingIsNeverProbed) {
  setHost(0, 100, 0);
  setHost(1, 200, 0);
  auto stuck = request(absl::nullopt); // no deadline: sent to host 0, and stays pending there (never answered)
  EXPECT_EQ(lb_->chooseHost(&stuck->context).host, hosts_[0]);
  ON_CALL(random_, random()).WillByDefault(Return(0)); // u = 0: heads whenever a coin is flipped
  advance(8000);
  setHost(0, 8000, 0);
  setHost(1, 9000, 0);
  auto r = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[1]); // host 0 is cheaper but pending: only host 1 probed
}

// Design: abstraction/ingress/load_balancer/design.md#filterprobe
TEST_F(PeakEwmaDeadlineProbeTest, ProbeAnswerReplacesTheAverageLaterSamplesAreTimeWeighted) {
  setHost(0, 2604, 0); // the worked example's average; 2604 ms > 2000 ms left: refused
  setHost(1, 9000, 0);
  ON_CALL(random_, random()).WillByDefault(Return(0)); // heads
  auto probe = request(2000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&probe->context).host, hosts_[0]); // both refused, never sent: the cheaper is probed
  probe.reset();
  auto data = hosts_[0]->typedLbPolicyData<PeakEwmaHostLbPolicyData>();
  ASSERT_TRUE(data.has_value());
  advance(400);
  data->recordRttSample(401, static_cast<uint64_t>(mono_ns_)); // the probe's answer
  advance(200);                                                // past the aggregation interval
  auto fold1 = request(absl::nullopt);
  lb_->chooseHost(&fold1->context);
  EXPECT_DOUBLE_EQ(data->getEwmaRtt(), 401.0); // ProbeSample: weight 1 (time-based would give 2517.6)
  fold1.reset();
  advance(400);
  data->recordRttSample(2000, static_cast<uint64_t>(mono_ns_)); // an ordinary sample: the mark was cleared
  advance(200);
  auto fold2 = request(absl::nullopt);
  lb_->chooseHost(&fold2->context);
  const double a = 1.0 - std::exp(-0.6 / 10.0); // dt 0.6 s since the probe's answer, tau 10 s
  EXPECT_NEAR(data->getEwmaRtt(), a * 2000 + (1 - a) * 401, 1e-6);
}

// Design: abstraction/ingress/load_balancer/design.md#filterprobe
TEST_F(PeakEwmaDeadlineProbeTest, LateRequestIsNeverProbed) {
  setHost(0, 8000, 0);
  setHost(1, 8000, 0);
  ON_CALL(random_, random()).WillByDefault(Return(0));
  expectTimer();
  auto late = request(0);
  EXPECT_EQ(lb_->chooseHost(&late->context).host, nullptr); // remaining <= 0: no backend, no coin
}

// BbrFilter: init_cwnd 4.
class PeakEwmaDeadlineBbrTest : public PeakEwmaDeadlineTest {
protected:
  void SetUp() override {
    config_.mutable_bbr()->mutable_init_cwnd()->set_value(4);
    config_.set_hopeless_drop(true);
    PeakEwmaDeadlineTest::SetUp();
  }
  BbrState& bbr(size_t i) { return hosts_[i]->typedLbPolicyData<PendingRequests>()->bbr(); }
  void fill(size_t i) { // the upstream filter's sends until host i's cwnd is full
    while (bbr(i).snapshot().inflight < bbr(i).snapshot().cwnd) {
      bbr(i).onSend(mono_ns_, [] { return uint64_t{0}; });
    }
  }
};

// Design: abstraction/ingress/load_balancer/design.md#bbradmit
TEST_F(PeakEwmaDeadlineBbrTest, LowestCostAmongHostsWithCwndRoom) {
  setHost(0, 100, 0); // cost 100
  setHost(1, 300, 0); // cost 300
  EXPECT_EQ(bbr(0).snapshot().cwnd, 4u); // init_cwnd from the config
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // RTT test ignored: cwnd room and cost
  fill(0);
  auto b = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]); // host 0's cwnd is full
  fill(1);
  expectTimer();
  auto c = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, nullptr); // no room anywhere: waits
  EXPECT_EQ(lb_->queueLength(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#bbradmit
TEST_F(PeakEwmaDeadlineBbrTest, RttTestIsNotApplied) {
  setHost(0, 9000, 0); // the RTT test would refuse it with 4 s left
  setHost(1, 9500, 0);
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]);
}

// Design: abstraction/ingress/load_balancer/design.md#bbradmit
TEST_F(PeakEwmaDeadlineBbrTest, RefusedRetryWaitsApart) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  fill(0);
  fill(1);
  expectTimer();
  auto r = request(4000 * kMs, 2); // an LB retry
  EXPECT_EQ(lb_->chooseHost(&r->context).host, nullptr);
  EXPECT_EQ(lb_->retryWaiters(), 1u);
  EXPECT_EQ(lb_->queueLength(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#bbradmit
TEST_F(PeakEwmaDeadlineBbrTest, NoDeadlineIsNeverFiltered) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  fill(0);
  fill(1);
  auto a = request(absl::nullopt);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // both full, still sent to the cheaper
}

// Design: abstraction/ingress/load_balancer/design.md#hopelessdrop
TEST_F(PeakEwmaDeadlineBbrTest, HopelessDropAtAdmission) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  auto measure = [&](size_t i, int64_t rtt_ms) { // one attempt answered after rtt_ms: RTprop = rtt_ms
    const BbrSendTag tag = bbr(i).onSend(mono_ns_, [] { return uint64_t{0}; });
    bbr(i).onAnswer(tag, mono_ns_ + rtt_ms * kMs, [] { return uint64_t{0}; });
  };
  measure(0, 400);
  auto unmeasured = request(10 * kMs);
  EXPECT_NE(lb_->chooseHost(&unmeasured->context).host, nullptr); // host 1 unmeasured: no early drop
  measure(1, 450);
  auto doomed = request(399 * kMs);
  const auto r = lb_->chooseHost(&doomed->context);
  EXPECT_EQ(r.host, nullptr); // 399 ms < min(400, 450): dropped at once, never queued
  EXPECT_EQ(r.cancelable, nullptr);
  EXPECT_EQ(lb_->queueLength(), 0u);
  auto fits = request(400 * kMs);
  EXPECT_NE(lb_->chooseHost(&fits->context).host, nullptr); // 400 < 400 is false: sent
}

// Design: abstraction/ingress/load_balancer/design.md#hopelessdrop
TEST_F(PeakEwmaDeadlineBbrTest, HopelessDropSkipsHostsInProbeRtt) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  const int64_t base = mono_ns_;
  auto answered = [&](size_t i, int64_t sent_ms, int64_t answered_ms) {
    const BbrSendTag tag = bbr(i).onSend(base + sent_ms * kMs, [] { return uint64_t{0}; });
    bbr(i).onAnswer(tag, base + answered_ms * kMs, [] { return uint64_t{0}; });
  };
  answered(0, 0, 400);         // host 0: RTprop 400 ms
  answered(1, 0, 400);         // host 1: RTprop 400 ms, stamped at 0.4 s
  answered(1, 500, 11100);     // expired: RTprop = 10.6 s, and host 1 enters PROBE_RTT
  ASSERT_EQ(bbr(1).snapshot().mode, BbrMode::ProbeRtt);
  ASSERT_NE(bbr(0).snapshot().mode, BbrMode::ProbeRtt);
  mono_ns_ = base + 20000 * kMs; // the balancer's clock past every pacing slot
  auto doomed = request(399 * kMs);
  EXPECT_EQ(lb_->chooseHost(&doomed->context).host, nullptr); // host 1 skipped: 399 < 400, dropped
  EXPECT_EQ(lb_->queueLength(), 0u);
  auto fits = request(3000 * kMs);
  EXPECT_NE(lb_->chooseHost(&fits->context).host, nullptr); // counted, 10.6 s would have dropped it
}

// Design: abstraction/ingress/load_balancer/design.md#hopelessdrop
TEST_F(PeakEwmaDeadlineBbrTest, HopelessDropDropsNothingWhenEveryHostIsInProbeRtt) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  const int64_t base = mono_ns_;
  auto answered = [&](size_t i, int64_t sent_ms, int64_t answered_ms) {
    const BbrSendTag tag = bbr(i).onSend(base + sent_ms * kMs, [] { return uint64_t{0}; });
    bbr(i).onAnswer(tag, base + answered_ms * kMs, [] { return uint64_t{0}; });
  };
  answered(0, 0, 400);
  answered(1, 0, 400);
  answered(0, 500, 67000);     // RTprop 66.5 s, PROBE_RTT
  answered(1, 500, 11500);     // RTprop 11 s, PROBE_RTT
  ASSERT_EQ(bbr(0).snapshot().mode, BbrMode::ProbeRtt);
  ASSERT_EQ(bbr(1).snapshot().mode, BbrMode::ProbeRtt);
  mono_ns_ = base + 70000 * kMs;
  auto r = request(3000 * kMs);
  EXPECT_NE(lb_->chooseHost(&r->context).host, nullptr); // every host skipped: not dropped, sent within the cwnd
}

// Design: abstraction/ingress/load_balancer/design.md#attemptloss
TEST_F(PeakEwmaDeadlineBbrTest, LossesFreeTheCwndOnlyDownToInflight) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  std::vector<BbrSendTag> tags;
  for (int k = 0; k < 4; ++k) {
    tags.push_back(bbr(0).onSend(mono_ns_, [] { return uint64_t{0}; }));
  }
  bbr(0).onLoss(tags[0], mono_ns_); // a hedge loser: cwnd = in flight (3)
  EXPECT_EQ(bbr(0).snapshot().cwnd, 3u);
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[1]); // host 0 is still full
}

// Design: abstraction/ingress/load_balancer/design.md#hostrtprop
TEST(HostRtpropTest, WorkedExample) {
  constexpr int64_t kMsNs = 1'000'000;
  HostRtprop r;
  EXPECT_FALSE(r.value().has_value());
  r.sample(400 * kMsNs, 400 * kMsNs, false);
  EXPECT_EQ(*r.value(), 400 * kMsNs); // first sample
  r.sample(450 * kMsNs, 1000 * kMsNs, false);
  EXPECT_EQ(*r.value(), 400 * kMsNs); // higher, not expired
  r.sample(390 * kMsNs, 2000 * kMsNs, false);
  EXPECT_EQ(*r.value(), 390 * kMsNs); // lower, stamped 2 s
  r.sample(500 * kMsNs, 12100 * kMsNs, false);
  EXPECT_EQ(*r.value(), 500 * kMsNs); // 12.1 > 2 + 10: expired
}

// HopelessDrop on the PeakEwmaDeadline (no bbr): the HostRtprop is the RTprop.
class PeakEwmaDeadlineHopelessTest : public PeakEwmaDeadlineTest {
protected:
  void SetUp() override {
    config_.set_hopeless_drop(true);
    PeakEwmaDeadlineTest::SetUp();
  }
  void measure(size_t i, int64_t rtt_ms) {
    hosts_[i]->typedLbPolicyData<PendingRequests>()->hostRtprop().sample(rtt_ms * kMs, mono_ns_, false);
  }
};

// Design: abstraction/ingress/load_balancer/design.md#hopelessdrop
TEST_F(PeakEwmaDeadlineHopelessTest, DropsBelowEveryHostRtprop) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  measure(0, 400);
  auto unmeasured = request(399 * kMs);
  EXPECT_EQ(lb_->chooseHost(&unmeasured->context).host, hosts_[0]); // host 1 unmeasured: no early drop
  measure(1, 450);
  auto doomed = request(399 * kMs);
  const auto r = lb_->chooseHost(&doomed->context);
  EXPECT_EQ(r.host, nullptr); // 399 ms < min(400, 450): dropped at once, never queued
  EXPECT_EQ(r.cancelable, nullptr);
  EXPECT_EQ(lb_->queueLength(), 0u);
  auto fits = request(500 * kMs);
  EXPECT_EQ(lb_->chooseHost(&fits->context).host, hosts_[0]); // 500 >= 400: the RTT test as before
}

// Design: abstraction/ingress/load_balancer/design.md#hopelessdrop
TEST_F(PeakEwmaDeadlineTest, HopelessDropOffByDefault) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  for (size_t i = 0; i < 2; ++i) {
    hosts_[i]->typedLbPolicyData<PendingRequests>()->hostRtprop().sample(400 * kMs, mono_ns_, false);
  }
  auto r = request(399 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[0]); // switch off: sent as before
}

// Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
TEST(QueueRtpropKeepTest, WorkedExample) {
  constexpr int64_t kRtprop = 400'000'000;
  constexpr int64_t kT = 4'000'000'000;
  EXPECT_TRUE(queueRtpropKeep(1.0, 0.0, kRtprop, 40, kT));   // n = 40: 400 ms
  EXPECT_TRUE(queueRtpropKeep(1.0, 2.0, kRtprop, 40, kT));   // n = 120: 1.2 s
  EXPECT_TRUE(queueRtpropKeep(1.0, 9.0, kRtprop, 40, kT));   // n = 400: exactly fits
  EXPECT_FALSE(queueRtpropKeep(1.0, 9.025, kRtprop, 40, kT)); // n = 401: 4.01 s
  EXPECT_TRUE(queueRtpropKeep(1.0, 50.0, absl::nullopt, 40, kT)); // RTprop unmeasured
  EXPECT_TRUE(queueRtpropKeep(1.0, 50.0, kRtprop, absl::nullopt, kT)); // WorkerCount unknown
  EXPECT_FALSE(queueRtpropKeep(2.0, 0.0, kRtprop, 40, 700'000'000)); // gamma 2: 800 ms > 700 ms
  EXPECT_TRUE(queueRtpropKeep(1.0, 50.0, kRtprop, 40, absl::nullopt)); // no deadline: never filtered
  EXPECT_FALSE(queueRtpropKeep(1.0, 0.0, absl::nullopt, absl::nullopt, 0)); // already late
}

// Design: abstraction/protocol/design.md#workercount
TEST(QueueRtpropKeepTest, ParseWorkerCount) {
  EXPECT_EQ(parseWorkerCount("40"), 40u);
  EXPECT_EQ(parseWorkerCount("4294967295"), 4294967295u);
  EXPECT_FALSE(parseWorkerCount("4294967296").has_value());
  EXPECT_FALSE(parseWorkerCount("0").has_value());
  EXPECT_FALSE(parseWorkerCount("040").has_value());
  EXPECT_FALSE(parseWorkerCount("+4").has_value());
  EXPECT_FALSE(parseWorkerCount("").has_value());
}

// Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
TEST(QueueRoundTest, PeakHeldForTheWindowAndFrozenWithoutRounds) {
  QueueRound q;
  q.onAnswer(q.onSend().prior_delivered, absl::nullopt); // no WorkerCount yet: no sample
  EXPECT_EQ(q.qMax(), 0.0);
  EXPECT_FALSE(q.workerCount().has_value());
  q.onAnswer(q.onSend().prior_delivered, 40u);
  EXPECT_EQ(q.round(), 2u);
  std::vector<uint64_t> tags;
  for (int i = 0; i < 401; ++i) {
    tags.push_back(q.onSend().prior_delivered);
  }
  EXPECT_EQ(q.inflight(), 401u);
  EXPECT_DOUBLE_EQ(q.qMax(), 9.025); // (401 - 40) / 40
  for (const uint64_t tag : tags) {
    q.onAnswer(tag, 40u); // the first ends round 3, the rest are in it
  }
  EXPECT_EQ(q.round(), 3u);
  EXPECT_EQ(q.inflight(), 0u);
  EXPECT_DOUBLE_EQ(q.qMax(), 9.025); // no new round without new sends: held (lockout)
  for (int j = 1; j <= 9; ++j) {
    q.onAnswer(q.onSend().prior_delivered, 40u); // one round per send and answer
  }
  EXPECT_EQ(q.round(), 12u);
  EXPECT_DOUBLE_EQ(q.qMax(), 9.025); // peak at round 2: 12 - 2 = 10, not > 10
  q.onAnswer(q.onSend().prior_delivered, 40u);
  EXPECT_EQ(q.qMax(), 0.0); // round 13: expired
  q.onSend();
  q.onEnd(); // ended without an answer: leaves n, no round
  EXPECT_EQ(q.round(), 13u);
  EXPECT_EQ(q.inflight(), 0u);
}

// QueueRtpropFilter on the PeakEwmaDeadline.
class PeakEwmaDeadlineQueueRtpropTest : public PeakEwmaDeadlineTest {
protected:
  void SetUp() override {
    config_.set_queue_rtprop(true);
    PeakEwmaDeadlineTest::SetUp();
  }
  // Host i: RTprop rtt_ms, WorkerCount 40, and n attempts in progress (sent, not answered).
  void load(size_t i, int64_t rtt_ms, int n) {
    auto pending = hosts_[i]->typedLbPolicyData<PendingRequests>();
    pending->hostRtprop().sample(rtt_ms * kMs, mono_ns_, false);
    pending->queueRound().onAnswer(pending->queueRound().onSend().prior_delivered, 40u);
    for (int j = 0; j < n; ++j) {
      pending->queueRound().onSend();
    }
  }
};

// Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
TEST_F(PeakEwmaDeadlineQueueRtpropTest, KeepsWhereQueueTimesRtpropFits) {
  setHost(0, 100, 0); // lower cost
  setHost(1, 300, 0);
  load(0, 400, 401); // (9.025 + 1) x 400 ms = 4.01 s
  load(1, 400, 400); // (9 + 1) x 400 ms = 4 s
  auto r = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[1]); // host 0 refused despite its lower cost
  auto none = request(3999 * kMs);
  expectTimer();
  EXPECT_EQ(lb_->chooseHost(&none->context).host, nullptr); // both refused: waits
  EXPECT_EQ(lb_->queueLength(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
TEST_F(PeakEwmaDeadlineQueueRtpropTest, ProvisionalRttIsNotApplied) {
  setHost(0, 100000, 0); // a 100 s RTT average would refuse host 0 under deadline_provisional_rtt
  setHost(1, 300000, 0);
  load(0, 400, 0);
  load(1, 400, 0);
  auto r = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[0]);
}

// Design: abstraction/ingress/load_balancer/design.md#cleanrtprop
TEST(CleanRtpropTest, WorkedExample) {
  constexpr int64_t kMsNs = 1'000'000;
  HostRtprop r;
  EXPECT_FALSE(r.cleanValue(0).has_value());
  r.sample(400 * kMsNs, 400 * kMsNs, true);
  EXPECT_EQ(*r.cleanValue(400 * kMsNs), 400 * kMsNs); // first sample
  r.sample(3500 * kMsNs, 1000 * kMsNs, false);
  EXPECT_EQ(*r.cleanValue(1000 * kMsNs), 400 * kMsNs); // not a CleanSample: HostRtprop only
  r.sample(390 * kMsNs, 2000 * kMsNs, true);
  EXPECT_EQ(*r.cleanValue(2000 * kMsNs), 390 * kMsNs); // lower, stamped 2 s
  EXPECT_EQ(*r.cleanValue(12000 * kMsNs), 390 * kMsNs); // 12 > 2 + 10 is false
  EXPECT_FALSE(r.cleanValue(12100 * kMsNs).has_value()); // stale: unmeasured
  r.sample(450 * kMsNs, 12500 * kMsNs, true);
  EXPECT_EQ(*r.cleanValue(12500 * kMsNs), 450 * kMsNs); // expired: replaced although higher
  EXPECT_EQ(*r.value(), 450 * kMsNs);                   // the HostRtprop expired too (12.5 > 2 + 10)
}

// Design: abstraction/ingress/load_balancer/design.md#queueprobe
TEST(QueueProbeKeepTest, WorkedExample) {
  constexpr int64_t kT = 4'000'000'000;
  EXPECT_TRUE(queueProbeKeep(1.0, 9.0, 400'000'000, 10, 9, kT));    // a free worker
  EXPECT_TRUE(queueProbeKeep(1.0, 9.0, 3'500'000'000, 10, 9, kT));  // a free worker: estimates not read
  EXPECT_TRUE(queueProbeKeep(1.0, 9.0, 400'000'000, 10, 10, kT));   // 10 x 400 ms = 4 s fits
  EXPECT_FALSE(queueProbeKeep(1.0, 9.0, 500'000'000, 10, 10, kT));  // 10 x 500 ms = 5 s
  EXPECT_TRUE(queueProbeKeep(1.0, 9.0, absl::nullopt, 10, 10, kT)); // no CleanSample in the window
  EXPECT_FALSE(queueProbeKeep(1.0, 0.0, absl::nullopt, 10, 0, 0));  // already late
  EXPECT_TRUE(queueProbeKeep(1.0, 9.0, 500'000'000, absl::nullopt, 50, kT)); // WorkerCount unknown
  EXPECT_TRUE(queueProbeKeep(1.0, 9.0, 500'000'000, 10, 50, absl::nullopt)); // no deadline
}

// Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
TEST(QueueRoundTest, CleanSampleWhenAWorkerIsFree) {
  QueueRound q;
  EXPECT_TRUE(q.onSend().clean); // WorkerCount unknown: clean
  q.onAnswer(0, 2u);             // k = 2, n = 0
  EXPECT_TRUE(q.onSend().clean);  // n = 1 <= 2
  EXPECT_TRUE(q.onSend().clean);  // n = 2 <= 2
  EXPECT_FALSE(q.onSend().clean); // n = 3: waits in the queue
}

// queue_rtprop_probe on the PeakEwmaDeadline, WorkerCount 10.
class PeakEwmaDeadlineQueueProbeTest : public PeakEwmaDeadlineTest {
protected:
  void SetUp() override {
    config_.set_queue_rtprop(true);
    config_.set_queue_probe(true);
    config_.set_hopeless_drop(true);
    PeakEwmaDeadlineTest::SetUp();
  }
  PendingRequests& pending(size_t i) { return *hosts_[i]->typedLbPolicyData<PendingRequests>(); }
  // Host i: one clean answer of rtt_ms, then n attempts in progress.
  void load(size_t i, int64_t rtt_ms, int n) {
    pending(i).hostRtprop().sample(rtt_ms * kMs, mono_ns_, true);
    pending(i).queueRound().onAnswer(pending(i).queueRound().onSend().prior_delivered, 10u);
    for (int j = 0; j < n; ++j) {
      pending(i).queueRound().onSend();
    }
  }
};

// Design: abstraction/ingress/load_balancer/design.md#queueprobe
TEST_F(PeakEwmaDeadlineQueueProbeTest, FreeWorkerKeepsARefusedHost) {
  setHost(0, 300, 0);
  setHost(1, 100, 0); // lower cost
  load(0, 400, 101); // q_max (101 - 10) / 10 = 9.1: 10.1 x 400 ms > 4 s
  load(1, 400, 101); // the same, and n stays 101: refused
  for (int j = 0; j < 92; ++j) {
    pending(0).queueRound().onEnd(); // host 0's attempts end: n = 9 < 10
  }
  EXPECT_DOUBLE_EQ(pending(0).queueRound().qMax(), 9.1);
  auto probe = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&probe->context).host, hosts_[0]); // QueueProbe, despite the higher cost
}

// Design: abstraction/ingress/load_balancer/design.md#cleanrtprop
TEST_F(PeakEwmaDeadlineQueueProbeTest, StaleCleanRtpropIsUnmeasured) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  load(0, 400, 101);
  load(1, 400, 101);
  pending(0).hostRtprop().sample(100 * kMs, mono_ns_, false); // not clean: ignored here
  advance(10001);                                              // both CleanRtprops stale
  auto r = request(300 * kMs); // HopelessDrop: none is not hopeless; both unmeasured: kept
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[0]);
}

// Design: abstraction/ingress/load_balancer/design.md#hopelessdrop
TEST_F(PeakEwmaDeadlineQueueProbeTest, HopelessDropUsesTheCleanRtprop) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  load(0, 400, 0);
  load(1, 450, 0);
  pending(0).hostRtprop().sample(100 * kMs, mono_ns_, false); // HostRtprop 100 ms, CleanRtprop 400 ms
  auto doomed = request(399 * kMs);
  EXPECT_EQ(lb_->chooseHost(&doomed->context).host, nullptr); // 399 < min(400, 450)
  EXPECT_EQ(lb_->queueLength(), 0u);
}

// OracleFilter: host 0 and host 1 with the given single-state scenarios and worker counts.
class PeakEwmaDeadlineOracleTest : public PeakEwmaDeadlineTest {
protected:
  void configure(uint64_t service0_us, uint64_t service1_us, uint32_t k, bool edf = false, bool hopeless = false,
                 uint32_t gate = 1, bool ldf = false, bool edf_fit = false) {
    auto* oracle = config_.mutable_oracle();
    oracle->set_seed(0);
    oracle->set_ldf(ldf);
    oracle->set_edf_fit(edf_fit);
    oracle->set_gate(gate);
    oracle->set_edf(edf);
    config_.set_hopeless_drop(hopeless);
    const uint64_t services[2] = {service0_us, service1_us};
    for (int i = 0; i < 2; ++i) {
      auto* s = oracle->add_servers();
      s->set_address("10.0.0." + std::to_string(i + 1) + ":8080");
      s->set_worker_count(k);
      s->set_stream(i);
      auto* st = s->add_states();
      st->set_name(services[i] == 0 ? "down" : "up");
      st->set_service_us(services[i]);
      st->set_stall(services[i] == 0);
      auto* e = s->add_schedule();
      e->set_at_ms(0);
      e->set_state(st->name());
    }
    PeakEwmaDeadlineTest::SetUp();
  }
  void SetUp() override {} // each test calls configure
  OracleHost& oracle(size_t i) { return hosts_[i]->typedLbPolicyData<PendingRequests>()->oracle(); }
  void expectSent(Request& r, size_t i) {
    EXPECT_CALL(r.context, onAsyncHostSelection(_, _))
        .WillOnce([this, i](Upstream::HostConstSharedPtr&& host, std::string&&) { EXPECT_EQ(host, hosts_[i]); });
  }
};

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, LeastEstimateAmongEligibleAndPacing) {
  configure(1600000, 400000, 10); // host 0 crawls (1.6 s), host 1 is fast (0.4 s)
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[1]); // least OracleEstimate
  auto b = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[0]); // host 1 paced (40 ms): the only eligible one
  Event::MockTimer* timer = expectTimer();
  auto c = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, nullptr); // both paced: waits
  EXPECT_EQ(lb_->oracleQueueLength(), 1u);
  advance(40);
  expectSent(*c, 1);
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 0u);
  EXPECT_EQ(oracle(1).inflight(), 2u);
  EXPECT_EQ(oracle(0).inflight(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, GateAndHeadOfLine) {
  configure(400000, 400000, 1);
  auto a = request(9000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // tie: the lower index
  auto b = request(9000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]);
  Event::MockTimer* timer = expectTimer();
  auto c = request(9000 * kMs);
  auto d = request(9000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, nullptr); // gate: inflight 1 = k everywhere
  EXPECT_EQ(lb_->chooseHost(&d->context).host, nullptr); // FIFO behind c
  oracle(1).end();                                       // host 1 answered
  advance(400);                                          // its pacing gap (400 ms div 1)
  expectSent(*c, 1);
  EXPECT_CALL(d->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 1u); // d waits: host 1 full again, host 0 still full
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, LateRetryIsSkippedNeverFailedAndLateFirstAttemptDropped) {
  configure(400000, 400000, 1);
  auto a = request(9000 * kMs);
  auto b = request(9000 * kMs);
  lb_->chooseHost(&a->context);
  lb_->chooseHost(&b->context);
  Event::MockTimer* timer = expectTimer();
  auto retry = request(100 * kMs, 2); // an LbRetry
  auto late = request(150 * kMs);
  auto f = request(9000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&retry->context).host, nullptr);
  EXPECT_EQ(lb_->chooseHost(&late->context).host, nullptr);
  EXPECT_EQ(lb_->chooseHost(&f->context).host, nullptr);
  advance(400);
  oracle(0).end();
  EXPECT_CALL(retry->context, onAsyncHostSelection(_, _)).Times(0); // late: skipped, stays until its request ends
  EXPECT_CALL(late->context, onAsyncHostSelection(_, _))
      .WillOnce([](Upstream::HostConstSharedPtr&& host, std::string&& details) {
        EXPECT_EQ(host, nullptr);
        EXPECT_EQ(details, std::string(kDroppedDetails));
      });
  expectSent(*f, 0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 1u); // the late retry
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, EdfSendsTheRetryFirst) {
  configure(400000, 400000, 1, /*edf=*/true);
  auto a = request(9000 * kMs);
  auto b = request(9000 * kMs);
  lb_->chooseHost(&a->context); // host 0 full
  lb_->chooseHost(&b->context); // host 1 full
  Event::MockTimer* timer = expectTimer();
  auto first5 = request(5000 * kMs);
  auto first6 = request(6000 * kMs);
  auto retry3 = request(3000 * kMs, 2);
  lb_->chooseHost(&first5->context);
  lb_->chooseHost(&first6->context);
  lb_->chooseHost(&retry3->context);
  EXPECT_EQ(lb_->oracleQueueLength(), 3u);
  advance(400);
  oracle(0).end(); // one worker free
  expectSent(*retry3, 0); // earliest deadline first: the retry, although it arrived last
  EXPECT_CALL(first5->context, onAsyncHostSelection(_, _)).Times(0);
  EXPECT_CALL(first6->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 2u);
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, RetryWithNoEligibleServerIsBypassed) {
  configure(0, 400000, 10, /*edf=*/true); // A stalled, B fast
  auto a = request(9000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[1]);
  Event::MockTimer* timer = expectTimer();
  auto retry = request(3000 * kMs, 2); // a's request retried: RetryElsewhere leaves only the stalled A
  ON_CALL(retry->context, shouldSelectAnotherHost(_))
      .WillByDefault([this](const Upstream::Host& host) { return &host == hosts_[1].get(); });
  EXPECT_EQ(lb_->chooseHost(&retry->context).host, nullptr);
  auto f = request(5000 * kMs); // B paced (40 ms): waits, behind the retry in EDF order
  EXPECT_EQ(lb_->chooseHost(&f->context).host, nullptr);
  EXPECT_EQ(lb_->oracleQueueLength(), 2u);
  advance(40);
  EXPECT_CALL(retry->context, onAsyncHostSelection(_, _)).Times(0); // bypassed, still waiting
  expectSent(*f, 1);                                                // not blocked by the retry
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, OracleHopelessDropsBelowTheLeastServiceTime) {
  configure(0, 1600000, 10, /*edf=*/false, /*hopeless=*/true); // A stalled, B crawls (1.6 s)
  auto doomed = request(1500 * kMs);
  const auto r = lb_->chooseHost(&doomed->context);
  EXPECT_EQ(r.host, nullptr);
  EXPECT_EQ(r.cancelable, nullptr); // dropped at once, never queued
  auto fits = request(1600 * kMs);
  EXPECT_EQ(lb_->chooseHost(&fits->context).host, hosts_[1]); // 1600 < 1600 is false
  Event::MockTimer* timer = expectTimer();
  auto waits = request(1700 * kMs); // host 1 paced (160 ms): waits
  EXPECT_EQ(lb_->chooseHost(&waits->context).host, nullptr);
  advance(150); // 1.55 s left < 1.6 s: dropped at the next tick
  EXPECT_CALL(waits->context, onAsyncHostSelection(_, _))
      .WillOnce([](Upstream::HostConstSharedPtr&& host, std::string&&) { EXPECT_EQ(host, nullptr); });
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 0u);
  auto retry = request(10 * kMs, 2); // an LbRetry is never dropped
  EXPECT_NE(lb_->chooseHost(&retry->context).cancelable, nullptr);
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, OracleHopelessNeverDropsWhenAllAreStalled) {
  configure(0, 0, 10, /*edf=*/false, /*hopeless=*/true);
  expectTimer();
  auto r = request(10 * kMs);
  EXPECT_NE(lb_->chooseHost(&r->context).cancelable, nullptr); // waits
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, OracleFitStallsTheQueueRatherThanSendLate) {
  configure(400000, 1600000, 10, /*edf=*/true); // A fast, B crawls
  auto a = request(3000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // least estimate
  auto b = request(3000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]); // A paced; 1.6 <= 3
  Event::MockTimer* timer = expectTimer();
  advance(160);                     // B's slot is open again, A's too
  oracle(0).commit(mono_ns_);       // A just took another request: paced for 40 ms
  auto tight = request(1000 * kMs); // fits only A
  auto behind = request(3000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&tight->context).host, nullptr); // B does not fit: waits for A
  EXPECT_EQ(lb_->chooseHost(&behind->context).host, nullptr); // behind the head (EDF)
  EXPECT_CALL(tight->context, onAsyncHostSelection(_, _)).Times(0);
  EXPECT_CALL(behind->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback(); // still paced: the queue stalls although B is free
  EXPECT_EQ(lb_->oracleQueueLength(), 2u);
  testing::Mock::VerifyAndClearExpectations(&tight->context);
  testing::Mock::VerifyAndClearExpectations(&behind->context);
  advance(40);
  expectSent(*tight, 0);
  expectSent(*behind, 1); // next in order; B fits it
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, GateTwoQueuesOneWaveWhenItFits) {
  configure(400000, 0, 1, /*edf=*/true, /*hopeless=*/false, /*gate=*/2); // A fast with 1 worker, B stalled
  auto a = request(3000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // free worker: 0.4 s
  advance(400);                                             // pacing gap 400 ms div 1
  Event::MockTimer* timer = expectTimer();
  auto tight = request(700 * kMs); // worker busy: 0.8 s > 0.7 s
  EXPECT_EQ(lb_->chooseHost(&tight->context).host, nullptr);
  auto roomy = request(900 * kMs); // behind tight under EDF
  EXPECT_EQ(lb_->chooseHost(&roomy->context).host, nullptr);
  EXPECT_CALL(tight->context, onAsyncHostSelection(_, _)).Times(0);
  EXPECT_CALL(roomy->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback(); // the head does not fit: the queue stalls
  testing::Mock::VerifyAndClearExpectations(&roomy->context);
  oracle(0).end(); // a answered: a free worker again
  expectSent(*tight, 0);
  timer->invokeCallback();
  EXPECT_EQ(oracle(0).inflight(), 1u);
}

// OracleLdf worked example, C = 2 (k = 1, two servers): deadlines 5, 6, 3, 7 s.
// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, LdfWindowLatestDeadlineFirstAndRefill) {
  configure(400000, 400000, 1, /*edf=*/false, /*hopeless=*/false, /*gate=*/1, /*ldf=*/true);
  auto x = request(9000 * kMs);
  auto y = request(9000 * kMs);
  lb_->chooseHost(&x->context); // host 0 full
  lb_->chooseHost(&y->context); // host 1 full
  Event::MockTimer* timer = expectTimer();
  auto d5 = request(5000 * kMs);
  auto d6 = request(6000 * kMs);
  auto d3 = request(3000 * kMs);
  auto d7 = request(7000 * kMs);
  for (auto* r : {d5.get(), d6.get(), d3.get(), d7.get()}) {
    EXPECT_EQ(lb_->chooseHost(&r->context).host, nullptr);
  }
  EXPECT_EQ(lb_->oracleQueueLength(), 4u);
  advance(400);
  oracle(0).end(); // one slot on host 0
  expectSent(*d6, 0); // window [5, 6]: the latest deadline; 7 is still in section 2
  for (auto* r : {d5.get(), d3.get(), d7.get()}) {
    EXPECT_CALL(r->context, onAsyncHostSelection(_, _)).Times(0);
  }
  timer->invokeCallback();
  for (auto* r : {d5.get(), d3.get(), d7.get()}) {
    testing::Mock::VerifyAndClearExpectations(&r->context);
  }
  oracle(1).end(); // one slot on host 1
  expectSent(*d5, 1); // window [5, 3] after the refill pulled 3 (the oldest), not 7
  EXPECT_CALL(d3->context, onAsyncHostSelection(_, _)).Times(0);
  EXPECT_CALL(d7->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 2u); // window [7, 3]
}

// OracleEdfFit worked example: host 0 crawls (1.6 s), host 1 is fast (0.4 s), k = 10. Host 1 is full, host 0 free:
// the entries with 0.54 s and 1.04 s left fit only host 1 and are passed over; the one with 2.34 s goes to host 0.
// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, EdfFitSendsTheFirstEntryThatFits) {
  configure(1600000, 400000, 10, /*edf=*/true, /*hopeless=*/false, /*gate=*/1, /*ldf=*/false, /*edf_fit=*/true);
  auto x = request(9000 * kMs);
  auto y = request(9000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&x->context).host, hosts_[1]);
  EXPECT_EQ(lb_->chooseHost(&y->context).host, hosts_[0]); // host 1 paced: the only eligible one
  for (int i = 0; i < 9; ++i) {
    oracle(1).commit(mono_ns_); // host 1: 10 in flight, the gate is closed
  }
  Event::MockTimer* timer = expectTimer();
  auto urgent = request(700 * kMs);
  auto mid = request(1200 * kMs);
  auto roomy = request(2500 * kMs);
  for (auto* r : {urgent.get(), mid.get(), roomy.get()}) {
    EXPECT_EQ(lb_->chooseHost(&r->context).host, nullptr); // host 0 paced (160 ms), host 1 full
  }
  advance(160); // host 0's pacing gap is over
  expectSent(*roomy, 0); // 2.34 s left >= 1.6 s
  EXPECT_CALL(urgent->context, onAsyncHostSelection(_, _)).Times(0);
  EXPECT_CALL(mid->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback(); // OracleEdf would stall on urgent here
  testing::Mock::VerifyAndClearExpectations(&urgent->context);
  testing::Mock::VerifyAndClearExpectations(&mid->context);
  EXPECT_EQ(lb_->oracleQueueLength(), 2u);
  oracle(1).end(); // a slot on host 1: the most urgent entry first
  expectSent(*urgent, 1);
  EXPECT_CALL(mid->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->oracleQueueLength(), 1u); // mid waits: host 1 paced again, host 0 too slow
}

// OracleEdfFit admission: an entry no server fits does not hold back a new request that one does.
// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, EdfFitAdmitsWhenNothingWaitingFits) {
  configure(1600000, 400000, 10, /*edf=*/true, /*hopeless=*/false, /*gate=*/1, /*ldf=*/false, /*edf_fit=*/true);
  auto x = request(9000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&x->context).host, hosts_[1]); // host 1 paced (40 ms)
  expectTimer();
  auto urgent = request(420 * kMs);
  EXPECT_EQ(lb_->chooseHost(&urgent->context).host, nullptr); // fits only host 1, paced: waits
  auto roomy = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&roomy->context).host, hosts_[0]); // nothing waiting fits: sent at once to host 0
  EXPECT_EQ(lb_->oracleQueueLength(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST_F(PeakEwmaDeadlineOracleTest, StalledServerIsNeverPicked) {
  configure(0, 400000, 10); // host 0 stalled from the start
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[1]);
  expectTimer();
  auto b = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, nullptr); // host 1 paced, host 0 stalled
  EXPECT_EQ(oracle(0).inflight(), 0u);
}

// TokenBucketFilter: slo 4 s, the other parameters at their defaults (init_r 50/s, max_tokens 10).
class PeakEwmaDeadlineTokenTest : public PeakEwmaDeadlineTest {
protected:
  void SetUp() override {
    config_.mutable_token_bucket()->mutable_slo()->set_seconds(4);
    PeakEwmaDeadlineTest::SetUp();
  }
  double tokens(size_t i) {
    return hosts_[i]->typedLbPolicyData<PendingRequests>()->tokenBucket().tokens(mono_ns_);
  }
};

// Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
TEST_F(PeakEwmaDeadlineTokenTest, BucketsStartEmptySoTheFirstRequestWaits) {
  setHost(0, 100, 0);
  setHost(1, 100, 0);
  expectTimer();
  auto r = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, nullptr);
  EXPECT_EQ(lb_->queueLength(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
TEST_F(PeakEwmaDeadlineTokenTest, LowestCostAmongHostsWithATokenTakesIt) {
  advance(20); // 50/s x 0.02 s = 1 token each
  setHost(0, 100, 0); // cost 100
  setHost(1, 300, 0); // cost 300
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // RTT test ignored: only tokens and cost
  EXPECT_DOUBLE_EQ(tokens(0), 0.0);
  auto b = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]); // host 0 has no token left
  expectTimer();
  auto c = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, nullptr); // no token anywhere: waits
  EXPECT_EQ(lb_->queueLength(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
TEST_F(PeakEwmaDeadlineTokenTest, RttTestIsNotApplied) {
  advance(20);
  setHost(0, 9000, 0); // the RTT test would refuse it with 4 s left
  setHost(1, 9500, 0);
  auto a = request(4000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]);
}

// Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
TEST_F(PeakEwmaDeadlineTokenTest, RetryTakesATokenAndIsRefusedWithoutOne) {
  advance(20);
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  auto a = request(4000 * kMs, 2); // an LB retry
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]);
  auto b = request(4000 * kMs, 2);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]);
  expectTimer();
  auto c = request(4000 * kMs, 2);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, nullptr); // refused: waits apart, re-checked every scan
  EXPECT_EQ(lb_->retryWaiters(), 1u);
  EXPECT_EQ(lb_->queueLength(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
TEST_F(PeakEwmaDeadlineTokenTest, NoDeadlineIsNeverFilteredAndTakesATokenIfAny) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  auto a = request(absl::nullopt);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // no token, still sent
  advance(20);
  auto b = request(absl::nullopt);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[0]);
  EXPECT_DOUBLE_EQ(tokens(0), 0.0); // it took the token it found
  EXPECT_DOUBLE_EQ(tokens(1), 1.0);
}

// Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
TEST_F(PeakEwmaDeadlineTokenTest, StuckAttemptHalvesTheStalledHostsRate) {
  setHost(0, 100, 0);
  setHost(1, 300, 0);
  auto stuck = request(absl::nullopt); // sent to host 0 and never answered: stays pending
  EXPECT_EQ(lb_->chooseHost(&stuck->context).host, hosts_[0]);
  auto& bucket0 = hosts_[0]->typedLbPolicyData<PendingRequests>()->tokenBucket();
  auto& bucket1 = hosts_[1]->typedLbPolicyData<PendingRequests>()->tokenBucket();
  advance(4000); // exactly the SLO: not past it
  auto a = request(absl::nullopt);
  lb_->chooseHost(&a->context);
  EXPECT_DOUBLE_EQ(bucket0.rate(), 50.0);
  advance(1); // 4.001 s > 4 s: StuckAttempt halves host 0 only
  auto b = request(absl::nullopt);
  lb_->chooseHost(&b->context);
  EXPECT_DOUBLE_EQ(bucket0.rate(), 25.0);
  EXPECT_DOUBLE_EQ(bucket1.rate(), 50.0);
  advance(1000); // still stuck, within the window
  auto c = request(absl::nullopt);
  lb_->chooseHost(&c->context);
  EXPECT_DOUBLE_EQ(bucket0.rate(), 25.0);
}

// Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
TEST_F(PeakEwmaDeadlineTokenTest, LateRequestGetsNoHost) {
  advance(20);
  setHost(0, 100, 0);
  setHost(1, 100, 0);
  expectTimer();
  auto late = request(0);
  EXPECT_EQ(lb_->chooseHost(&late->context).host, nullptr);
  EXPECT_DOUBLE_EQ(tokens(0), 1.0); // no token taken
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, NoDeadlineHeaderTakesLowestCostOverAllHosts) {
  setHost(0, 100, 5); // cost 600
  setHost(1, 100, 1); // cost 200
  auto r = request(absl::nullopt);
  auto response = lb_->chooseHost(&r->context);
  EXPECT_EQ(response.host, hosts_[1]);
  EXPECT_EQ(response.cancelable, nullptr);
  EXPECT_EQ(lb_->queueLength(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, RttEqualToTimeLeftPassesOneNanosecondMoreWaits) {
  setHost(0, 4000, 9); // RTT 4000 ms (cost 40 s: the test does not use the active requests)
  setHost(1, 8000, 0); // RTT 8000 ms
  auto equal = request(4000 * kMs);
  auto response = lb_->chooseHost(&equal->context);
  EXPECT_EQ(response.host, hosts_[0]); // 4000 ms is not > 4000 ms: kept

  expectTimer();
  auto tight = request(4000 * kMs - 1);
  response = lb_->chooseHost(&tight->context);
  EXPECT_EQ(response.host, nullptr); // 4000 ms > 4e9 - 1 ns: rejected everywhere, waits
  EXPECT_NE(response.cancelable, nullptr);
  EXPECT_EQ(lb_->queueLength(), 1u);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, ChoiceAmongKeptIsLowestCost) {
  setHost(0, 100, 50); // RTT 100 ms, cost 5100
  setHost(1, 400, 1);  // RTT 400 ms, cost 800: both kept with 1 s left, host 1 is cheaper
  auto r = request(1000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[1]);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, HostWithoutSampleIsEligible) {
  setHost(0, 0, 3);   // no RTT sample: eligible whatever the deadline
  setHost(1, 400, 0); // RTT 400 ms > 100 ms left
  auto r = request(100 * kMs);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[0]);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, TiesBrokenAtRandom) {
  setHost(0, 100, 1);
  setHost(1, 100, 1);
  auto r = request(1000 * kMs);
  EXPECT_CALL(random_, random()).WillOnce(Return(1)).WillOnce(Return(2));
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[1]);
  EXPECT_EQ(lb_->chooseHost(&r->context).host, hosts_[0]);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, FifoAdmissionScanSendsOldestFirstAndDropsPastDeadline) {
  setHost(0, 10000, 9); // RTT 10 s
  setHost(1, 10000, 9); // RTT 10 s
  Event::MockTimer* timer = expectTimer();
  auto a = request(5000 * kMs);
  auto ra = lb_->chooseHost(&a->context);
  EXPECT_EQ(ra.host, nullptr);
  EXPECT_TRUE(timer->enabled_);

  setHost(1, 2000, 1); // host 1 now has RTT 2 s
  auto b = request(1000 * kMs); // 1 s left: host 1 would not fit anyway, but it must not overtake A
  auto c = request(9000 * kMs); // would fit host 1 now, but the queue is not empty: waits (FIFO)
  EXPECT_EQ(lb_->chooseHost(&b->context).host, nullptr);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, nullptr);
  EXPECT_EQ(lb_->queueLength(), 3u);

  // Scan: A fits host 1 (2 s <= 5 s), B does not (2 s > 1 s) and stays, C fits.
  EXPECT_CALL(a->context, onAsyncHostSelection(_, _))
      .WillOnce([this](Upstream::HostConstSharedPtr&& host, std::string&& details) {
        EXPECT_EQ(host, hosts_[1]);
        EXPECT_EQ(details, "");
      });
  EXPECT_CALL(c->context, onAsyncHostSelection(_, _))
      .WillOnce([this](Upstream::HostConstSharedPtr&& host, std::string&&) { EXPECT_EQ(host, hosts_[1]); });
  EXPECT_CALL(b->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->queueLength(), 1u);
  EXPECT_TRUE(timer->enabled_); // re-armed: B still waits
  testing::Mock::VerifyAndClearExpectations(&b->context);

  // B's deadline passes: dropped with no host.
  now_ns_ += 1000 * kMs;
  EXPECT_CALL(b->context, onAsyncHostSelection(_, _))
      .WillOnce([](Upstream::HostConstSharedPtr&& host, std::string&& details) {
        EXPECT_EQ(host, nullptr);
        EXPECT_EQ(details, std::string(kDroppedDetails));
      });
  timer->invokeCallback();
  EXPECT_EQ(lb_->queueLength(), 0u);
  EXPECT_FALSE(timer->enabled_);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, AlreadyLateWaitsThenIsDropped) {
  setHost(0, 100, 0);
  setHost(1, 100, 0);
  Event::MockTimer* timer = expectTimer();
  auto r = request(0); // deadline == now: passes nowhere
  EXPECT_EQ(lb_->chooseHost(&r->context).host, nullptr);
  EXPECT_CALL(r->context, onAsyncHostSelection(_, _))
      .WillOnce([](Upstream::HostConstSharedPtr&& host, std::string&&) { EXPECT_EQ(host, nullptr); });
  timer->invokeCallback();
  EXPECT_EQ(lb_->queueLength(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, CancelledRequestIsRemovedWithoutCallback) {
  setHost(0, 10000, 9);
  setHost(1, 10000, 9);
  Event::MockTimer* timer = expectTimer();
  auto r = request(5000 * kMs);
  auto response = lb_->chooseHost(&r->context);
  ASSERT_NE(response.cancelable, nullptr);
  response.cancelable->cancel();
  response.cancelable.reset();
  setHost(1, 1000, 0); // would fit now
  EXPECT_CALL(r->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->queueLength(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, RetryIsPickedAtOnceEvenWhileFirstAttemptsWait) {
  setHost(0, 10000, 9); // RTT 10 s
  setHost(1, 10000, 9); // RTT 10 s
  expectTimer();
  auto first = request(5000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&first->context).host, nullptr); // waits in the FIFO
  setHost(1, 2000, 1);                                        // host 1 now has RTT 2 s
  auto retry = request(9000 * kMs, 2);
  auto response = lb_->chooseHost(&retry->context);
  EXPECT_EQ(response.host, hosts_[1]); // not behind the FIFO
  EXPECT_EQ(lb_->queueLength(), 1u);
  EXPECT_EQ(lb_->retryWaiters(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, RefusedRetryIsRecheckedAndSentLater) {
  setHost(0, 10000, 9);
  setHost(1, 10000, 9);
  Event::MockTimer* timer = expectTimer();
  auto retry = request(5000 * kMs, 2);
  auto response = lb_->chooseHost(&retry->context);
  EXPECT_EQ(response.host, nullptr);
  EXPECT_NE(response.cancelable, nullptr); // refused: the router waits on it
  EXPECT_EQ(lb_->retryWaiters(), 1u);
  EXPECT_EQ(lb_->queueLength(), 0u); // not a FIFO entry

  EXPECT_CALL(retry->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback(); // still nothing fits
  EXPECT_EQ(lb_->retryWaiters(), 1u);
  EXPECT_TRUE(timer->enabled_);
  testing::Mock::VerifyAndClearExpectations(&retry->context);

  setHost(0, 2000, 1); // host 0 now has RTT 2 s
  EXPECT_CALL(retry->context, onAsyncHostSelection(_, _))
      .WillOnce([this](Upstream::HostConstSharedPtr&& host, std::string&&) { EXPECT_EQ(host, hosts_[0]); });
  timer->invokeCallback();
  EXPECT_EQ(lb_->retryWaiters(), 0u);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, RefusedRetryIsNeverDroppedPastItsDeadline) {
  setHost(0, 10000, 9);
  setHost(1, 10000, 9);
  Event::MockTimer* timer = expectTimer();
  auto retry = request(5000 * kMs, 2);
  EXPECT_EQ(lb_->chooseHost(&retry->context).host, nullptr);
  now_ns_ += 6000 * kMs; // past its deadline
  EXPECT_CALL(retry->context, onAsyncHostSelection(_, _)).Times(0); // no 503 for the whole request
  timer->invokeCallback();
  timer->invokeCallback();
  EXPECT_EQ(lb_->retryWaiters(), 1u);
  EXPECT_TRUE(timer->enabled_);
}

// Design: abstraction/ingress/load_balancer/design.md#peakewmadeadline
TEST_F(PeakEwmaDeadlineTest, CancelledRetryIsRemovedWithoutCallback) {
  setHost(0, 10000, 9);
  setHost(1, 10000, 9);
  Event::MockTimer* timer = expectTimer();
  auto retry = request(5000 * kMs, 2);
  auto response = lb_->chooseHost(&retry->context);
  ASSERT_NE(response.cancelable, nullptr);
  response.cancelable->cancel(); // the earlier attempt answered: the router ends the request
  response.cancelable.reset();
  setHost(1, 1000, 0);
  EXPECT_CALL(retry->context, onAsyncHostSelection(_, _)).Times(0);
  timer->invokeCallback();
  EXPECT_EQ(lb_->retryWaiters(), 0u);
  EXPECT_FALSE(timer->enabled_);
}

// ProvisionalCurrentRTT: a host's oldest pending request counts as answered now (deadline_lb.h).
// Design: abstraction/ingress/load_balancer/design.md#provisionalcurrentrtt
// Design: abstraction/ingress/load_balancer/design.md#worked-examples
TEST_F(PeakEwmaDeadlineTest, StalledHostIsRejectedByProvisionalRtt) {
  setHost(0, 400, 0);
  setHost(1, 400, 0);
  auto a = request(17000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]); // tie, random 0: host 0; A stays pending there
  advance(10000);                                           // 10 s: host 0 never answers
  setHost(1, 400, 0);                                       // host 1 keeps answering (sampled now)
  // Host 0: L = 10000 ms, alpha = 1 - e^-1 = 0.63212: 0.36788 * 400 + 0.63212 * 10000 = 6468 ms.
  auto b = request(5000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]); // 6468 ms > 5 s left: host 0 rejected
  auto c = request(7000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, hosts_[0]); // 6468 ms <= 7 s: kept (tie, random 0: host 0)
}

// Design: abstraction/ingress/load_balancer/design.md#provisionalcurrentrtt
TEST_F(PeakEwmaDeadlineTest, FinishedRequestIsNoLongerPending) {
  setHost(0, 400, 0);
  setHost(1, 400, 0);
  auto a = request(17000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]);
  advance(10000);
  setHost(1, 400, 0);
  a.reset(); // A's stream ended: its pending entry is removed with its filter state
  auto b = request(5000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[0]); // nothing pending: provisional = 400 ms, kept
}

// Design: abstraction/ingress/load_balancer/design.md#provisionalcurrentrtt
TEST_F(PeakEwmaDeadlineTest, HostWithoutSampleButPendingUsesThePendingLatency) {
  setHost(0, 0, 0);   // no RTT sample yet: cost 10 (default RTT), the cheaper host
  setHost(1, 400, 0); // cost 400
  auto a = request(17000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&a->context).host, hosts_[0]);
  advance(10000);
  setHost(1, 400, 0);
  auto b = request(5000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&b->context).host, hosts_[1]); // host 0: provisional = L = 10 s > 5 s
  auto c = request(11000 * kMs);
  EXPECT_EQ(lb_->chooseHost(&c->context).host, hosts_[0]); // 10 s <= 11 s: kept, and still the cheaper host
}

// RetryElsewhere: a retry never goes back to a backend the router's previous_hosts predicate excludes.
// Design: abstraction/ingress/load_balancer/design.md#lbpolicy
TEST_F(PeakEwmaDeadlineTest, RetryAvoidsExcludedBackend) {
  setHost(0, 400, 0);
  setHost(1, 400, 0); // tie: random 0 would pick host 0
  auto retry = request(17000 * kMs, 2);
  ON_CALL(retry->context, shouldSelectAnotherHost(_))
      .WillByDefault([this](const Upstream::Host& host) { return &host == hosts_[0].get(); });
  EXPECT_EQ(lb_->chooseHost(&retry->context).host, hosts_[1]);
}

// Design: abstraction/ingress/load_balancer/design.md#lbpolicy
TEST_F(PeakEwmaDeadlineTest, AllBackendsExcludedFallsBackToAll) {
  setHost(0, 400, 0);
  setHost(1, 400, 0);
  auto retry = request(17000 * kMs, 2);
  ON_CALL(retry->context, shouldSelectAnotherHost(_)).WillByDefault(Return(true));
  EXPECT_EQ(lb_->chooseHost(&retry->context).host, hosts_[0]); // nothing left: exclusion ignored
}

} // namespace
} // namespace PeakEwma
} // namespace LoadBalancingPolicies
} // namespace Extensions
} // namespace Envoy
