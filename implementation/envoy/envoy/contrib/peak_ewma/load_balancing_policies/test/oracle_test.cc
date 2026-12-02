// Source: abstraction/ingress/load_balancer/design.md (load_balancer v0.37.0)
// validation/envoy-god: ScenarioMirror and OracleHost against the spec's worked examples.
#include <cstdint>

#include "contrib/peak_ewma/load_balancing_policies/source/oracle.h"
#include "gtest/gtest.h"

namespace Envoy {
namespace Extensions {
namespace LoadBalancingPolicies {
namespace PeakEwma {
namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kS = 1'000'000'000;

// Design: abstraction/ingress/load_balancer/design.md#scenariomirror
TEST(ScenarioMirrorTest, SeedAndFirstDrawMatchTheServer) {
  EXPECT_EQ(deriveSeed(42, kStreamServerScenario, 0), 7197217839792819605ULL);
  Xoshiro256ss rng(7197217839792819605ULL);
  EXPECT_DOUBLE_EQ(rng.nextUnit(), 0.64914772414042154);
  EXPECT_DOUBLE_EQ(rng.nextUnit(), 0.58157259907852199);
}

// Design: abstraction/ingress/load_balancer/design.md#scenariomirror
TEST(ScenarioMirrorTest, MarkovWorkedExample) {
  ScenarioSpec spec; // states: 0 down (stall), 1 fast (400 ms); rows in name order: down, fast
  spec.states = {{"down", 0, true}, {"fast", 400000, false}};
  spec.markov = true;
  spec.initial = 1;
  spec.step_ns = 1000 * kMs;
  spec.rows = {{{0, 0.7}, {1, 0.3}}, {{0, 0.6}, {1, 0.4}}};
  ScenarioMirror m(spec, 42);
  EXPECT_EQ(m.stateAt(5 * kS).name, "fast"); // unarmed: the first state
  m.arm(0);
  EXPECT_EQ(m.stateAt(1500 * kMs).name, "fast");
  EXPECT_EQ(m.stateAt(2500 * kMs).name, "down");
  EXPECT_EQ(m.stateAt(3200 * kMs).name, "fast");
  EXPECT_EQ(m.stateAt(4500 * kMs).name, "down");
  EXPECT_EQ(m.stateAt(6500 * kMs).name, "down");
  EXPECT_EQ(m.stateAt(2500 * kMs).name, "down"); // an earlier time after the chain moved on
}

// Design: abstraction/ingress/load_balancer/design.md#scenariomirror
TEST(ScenarioMirrorTest, ScheduleWorkedExample) {
  ScenarioSpec spec;
  spec.states = {{"fast", 400000, false}, {"down", 0, true}, {"slow", 800000, false}};
  spec.schedule = {{0, 0}, {60 * kS, 1}, {80 * kS, 2}};
  ScenarioMirror m(spec, 0);
  m.arm(10 * kS);
  EXPECT_EQ(m.stateAt(5 * kS).name, "fast"); // before the arm: t = 0
  EXPECT_EQ(m.stateAt(10 * kS + 60 * kS - 1).name, "fast");
  EXPECT_EQ(m.stateAt(10 * kS + 60 * kS).name, "down");
  EXPECT_EQ(m.stateAt(10 * kS + 80 * kS).name, "slow");
  EXPECT_EQ(m.stateAt(10 * kS + 500 * kS).name, "slow");
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST(OracleHostTest, WorkedExample) {
  ScenarioSpec spec;
  spec.states = {{"fast", 400000, false}, {"down", 0, true}, {"crawl", 1600000, false}};
  spec.schedule = {{0, 0}, {60 * kS, 1}, {80 * kS, 2}};
  OracleHost o;
  o.init(0, 10, spec, 0);
  o.commit(0); // armed at t = 0
  o.end();
  o.commit(850 * kMs);
  o.commit(900 * kMs);
  o.commit(950 * kMs);
  EXPECT_EQ(o.inflight(), 3u);
  EXPECT_TRUE(o.eligible(1 * kS)); // 50 ms >= 400 ms div 10
  EXPECT_DOUBLE_EQ(o.estimate(1 * kS), 0.4);
  o.commit(970 * kMs);
  EXPECT_FALSE(o.eligible(1 * kS)); // 30 ms < 40 ms: paced
  for (int i = 0; i < 6; ++i) {
    o.commit(500 * kMs);
  }
  EXPECT_EQ(o.inflight(), 10u);
  EXPECT_FALSE(o.eligible(2 * kS));                   // gate
  EXPECT_DOUBLE_EQ(o.estimate(2 * kS), 0.8);          // 0.4 + 0.4
  EXPECT_EQ(o.estimate(59800 * kMs), OracleHost::kInfinity); // down at 60.2 s
  for (int i = 0; i < 10; ++i) {
    o.end();
  }
  o.commit(59900 * kMs);
  o.end();
  EXPECT_FALSE(o.eligible(70 * kS)); // down: stalled
  EXPECT_EQ(o.estimate(70 * kS), OracleHost::kInfinity);
  EXPECT_TRUE(o.eligible(81 * kS));
  EXPECT_DOUBLE_EQ(o.estimate(81 * kS), 1.6);
  o.end();
  EXPECT_EQ(o.inflight(), 0u); // never below 0
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST(OracleHostTest, GateTwoWorkedExample) {
  ScenarioSpec spec;
  spec.states = {{"fast", 400000, false}, {"down", 0, true}, {"crawl", 1600000, false}};
  spec.schedule = {{0, 0}, {60 * kS, 1}, {80 * kS, 2}};
  OracleHost o;
  o.init(0, 10, spec, 0, /*gate=*/2);
  for (int i = 0; i < 15; ++i) {
    o.commit(900 * kMs); // armed at 0.9 s; t below counts from the arm
  }
  EXPECT_TRUE(o.eligible(1900 * kMs));          // 15 < 20
  EXPECT_DOUBLE_EQ(o.estimate(1900 * kMs), 0.8); // workers full: 0.4 + 0.4
  EXPECT_DOUBLE_EQ(o.estimate(900 * kMs + 59500 * kMs), 0.8);
  EXPECT_EQ(o.estimate(900 * kMs + 59700 * kMs), OracleHost::kInfinity); // down at 60.1 s
  for (int i = 0; i < 5; ++i) {
    o.commit(1000 * kMs);
  }
  EXPECT_FALSE(o.eligible(5 * kS)); // 20 >= 2 x 10
}

// Design: abstraction/ingress/load_balancer/design.md#oraclefilter
TEST(OracleHostTest, PaceWorkedExample) {
  ScenarioSpec spec;
  spec.states = {{"fast", 400000, false}, {"crawl", 1600000, false}};
  spec.schedule = {{0, 0}, {60 * kS, 1}};
  OracleHost o;
  o.init(0, 10, spec, 0, /*gate=*/2, /*pace=*/1.25);
  o.commit(0);
  EXPECT_FALSE(o.eligible(32 * kMs - 1)); // gap floor(4e8 / 12.5) = 32 ms
  EXPECT_TRUE(o.eligible(32 * kMs));
  o.commit(60 * kS);
  EXPECT_FALSE(o.eligible(60 * kS + 128 * kMs - 1)); // crawl: floor(1.6e9 / 12.5) = 128 ms
  EXPECT_TRUE(o.eligible(60 * kS + 128 * kMs));
  OracleHost one;
  one.init(0, 1, spec, 0, 2, 1.25);
  one.commit(0);
  EXPECT_FALSE(one.eligible(320 * kMs - 1)); // k = 1: floor(4e8 / 1.25) = 320 ms
  EXPECT_TRUE(one.eligible(320 * kMs));
}

} // namespace
} // namespace PeakEwma
} // namespace LoadBalancingPolicies
} // namespace Extensions
} // namespace Envoy
