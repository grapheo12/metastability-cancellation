#pragma once

// Source: abstraction/ingress/load_balancer/design.md (load_balancer v0.39.0)
// impl/envoy (cancellation testbed): the testbed_bbr upstream filter. One instance per upstream attempt: decodeHeaders
// (the attempt's request is sent) calls the host's BbrState onSend, encodeHeaders (response headers, whatever the
// status) onAnswer, and onDestroy without response headers onCancel if another attempt of the request already
// answered (HedgeCancel), else onLoss (abstraction/ingress/load_balancer/design.md#deliveryratesample, #attemptloss).
// The answer is marked in the request's filter state, which every attempt's upstream filters share; the winner's
// response headers pass this filter before the router resets the other attempts. Every answer also feeds the
// host's HostRtprop (#hostrtprop), with or without bbr, for the HopelessDrop.

#include <cstdint>

#include "envoy/common/random_generator.h"
#include "envoy/common/time.h"
#include "envoy/http/filter.h"
#include "envoy/stream_info/filter_state.h"
#include "envoy/upstream/upstream.h"

#include "source/extensions/filters/http/common/pass_through_filter.h"

#include "contrib/peak_ewma/load_balancing_policies/source/bbr.h"

namespace Envoy {
namespace Extensions {
namespace HttpFilters {
namespace TestbedBbr {

// Filter state key of the mark "an attempt of this request has answered".
constexpr absl::string_view kBbrAnsweredKey = "envoy.testbed.bbr.answered";

class BbrAnswered : public StreamInfo::FilterState::Object {};

class BbrAttemptFilter : public Http::PassThroughFilter {
public:
  BbrAttemptFilter(TimeSource& time_source, Random::RandomGenerator& random)
      : time_source_(time_source), random_(random) {}

  Http::FilterHeadersStatus decodeHeaders(Http::RequestHeaderMap& headers, bool end_stream) override;
  Http::FilterHeadersStatus encodeHeaders(Http::ResponseHeaderMap& headers, bool end_stream) override;
  void onDestroy() override;

private:
  int64_t monoNowNs() const;
  int64_t unixNowNs() const;

  TimeSource& time_source_;
  Random::RandomGenerator& random_;
  Upstream::HostDescriptionConstSharedPtr host_;
  LoadBalancingPolicies::PeakEwma::BbrSendTag tag_;
  int64_t sent_mono_ns_{0}; // when the attempt's request was sent
  uint64_t queue_prior_delivered_{0}; // QueueRtpropFilter tag (queue_on_send)
  bool queue_clean_{false};           // its CleanSample flag (queue_on_send)
  bool bbr_{false};         // the host's BbrState is initialized (lb_filter = bbr)
  bool sent_{false};        // the attempt was sent to a host balanced by peak_ewma_deadline
  bool resolved_{false}; // onAnswer or onLoss was called
};

} // namespace TestbedBbr
} // namespace HttpFilters
} // namespace Extensions
} // namespace Envoy
