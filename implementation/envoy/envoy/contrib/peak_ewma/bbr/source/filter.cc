// Source: abstraction/ingress/load_balancer/design.md (load_balancer v0.35.0)
#include "contrib/peak_ewma/bbr/source/filter.h"

#include <chrono>

#include "contrib/peak_ewma/load_balancing_policies/source/deadline_lb.h"

namespace Envoy {
namespace Extensions {
namespace HttpFilters {
namespace TestbedBbr {

using LoadBalancingPolicies::PeakEwma::bbrTrace;
using LoadBalancingPolicies::PeakEwma::PendingRequests;

int64_t BbrAttemptFilter::monoNowNs() const {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(time_source_.monotonicTime().time_since_epoch())
      .count();
}

int64_t BbrAttemptFilter::unixNowNs() const {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(time_source_.systemTime().time_since_epoch()).count();
}

// Design: abstraction/ingress/load_balancer/design.md#deliveryratesample
Http::FilterHeadersStatus BbrAttemptFilter::decodeHeaders(Http::RequestHeaderMap&, bool) {
  const auto upstream = decoder_callbacks_->streamInfo().upstreamInfo();
  if (sent_ || upstream == nullptr || upstream->upstreamHost() == nullptr) {
    return Http::FilterHeadersStatus::Continue;
  }
  auto pending = upstream->upstreamHost()->typedLbPolicyData<PendingRequests>();
  if (!pending.has_value()) {
    return Http::FilterHeadersStatus::Continue; // not balanced by peak_ewma_deadline
  }
  host_ = upstream->upstreamHost(); // this attempt's host
  sent_mono_ns_ = monoNowNs();
  sent_ = true;
  // Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
  const auto queue_tag = pending->queueRound().onSend(); // queue_on_send
  queue_prior_delivered_ = queue_tag.prior_delivered;
  queue_clean_ = queue_tag.clean;
  bbr_ = pending->bbr().initialized();
  if (bbr_) {
    tag_ = pending->bbr().onSend(sent_mono_ns_, [this]() { return random_.random(); });
    bbrTrace(unixNowNs(), "send", host_->address()->asString(), pending->bbr().snapshot(), 0.0);
  }
  return Http::FilterHeadersStatus::Continue;
}

// Design: abstraction/ingress/load_balancer/design.md#deliveryratesample
Http::FilterHeadersStatus BbrAttemptFilter::encodeHeaders(Http::ResponseHeaderMap& headers, bool) {
  if (!sent_ || resolved_) {
    return Http::FilterHeadersStatus::Continue;
  }
  resolved_ = true; // the attempt answered (response headers, whatever the status)
  StreamInfo::FilterState& state = *decoder_callbacks_->streamInfo().filterState();
  if (!state.hasDataWithName(kBbrAnsweredKey)) { // HedgeCancel for the request's other attempts
    state.setData(kBbrAnsweredKey, std::make_shared<BbrAnswered>(), StreamInfo::FilterState::LifeSpan::FilterChain);
  }
  auto pending = host_->typedLbPolicyData<PendingRequests>();
  if (!pending.has_value()) {
    return Http::FilterHeadersStatus::Continue;
  }
  const int64_t now = monoNowNs();
  // Design: abstraction/ingress/load_balancer/design.md#oraclefilter
  if (pending->oracle().initialized()) {
    pending->oracle().end(); // oracle_on_end: answered
  }
  // Design: abstraction/ingress/load_balancer/design.md#hostrtprop
  pending->hostRtprop().sample(now - sent_mono_ns_, now, queue_clean_); // attempt_answered
  // Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
  const auto worker_threads = headers.get(Http::LowerCaseString("x-worker-threads"));
  pending->queueRound().onAnswer( // queue_on_answer, with the answer's WorkerCount
      queue_prior_delivered_,
      worker_threads.empty() ? absl::nullopt
                             : LoadBalancingPolicies::PeakEwma::parseWorkerCount(
                                   worker_threads[0]->value().getStringView()));
  if (bbr_) {
    pending->bbr().onAnswer(tag_, now, [this]() { return random_.random(); });
    bbrTrace(unixNowNs(), "answer", host_->address()->asString(), pending->bbr().snapshot(),
             static_cast<double>(now - tag_.send_ns) / 1e6);
  }
  return Http::FilterHeadersStatus::Continue;
}

// Design: abstraction/ingress/load_balancer/design.md#attemptloss
void BbrAttemptFilter::onDestroy() {
  if (!sent_ && !resolved_) {
    // Design: abstraction/ingress/load_balancer/design.md#oraclefilter
    // Picked but never sent (the request ended first): the upstream request still knows its host.
    resolved_ = true;
    const auto upstream = decoder_callbacks_->streamInfo().upstreamInfo();
    if (upstream != nullptr && upstream->upstreamHost() != nullptr) {
      auto pending = upstream->upstreamHost()->typedLbPolicyData<PendingRequests>();
      if (pending.has_value() && pending->oracle().initialized()) {
        pending->oracle().end(); // oracle_on_end: its request ended before the send
      }
    }
    return;
  }
  if (!sent_ || resolved_) {
    return;
  }
  resolved_ = true; // ended without response headers
  auto pending = host_->typedLbPolicyData<PendingRequests>();
  if (!pending.has_value()) {
    return;
  }
  // Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
  pending->queueRound().onEnd(); // leaves the attempts in progress; no answer, so no round
  // Design: abstraction/ingress/load_balancer/design.md#oraclefilter
  if (pending->oracle().initialized()) {
    pending->oracle().end(); // oracle_on_end: ended without an answer
  }
  if (!bbr_) {
    return;
  }
  const int64_t now = monoNowNs();
  // HedgeCancel if another attempt of this request already answered, else an AttemptLoss.
  const bool cancel = decoder_callbacks_->streamInfo().filterState()->hasDataWithName(kBbrAnsweredKey);
  if (cancel) {
    pending->bbr().onCancel(tag_, now);
  } else {
    pending->bbr().onLoss(tag_, now);
  }
  bbrTrace(unixNowNs(), cancel ? "cancel" : "loss", host_->address()->asString(), pending->bbr().snapshot(),
           static_cast<double>(now - tag_.send_ns) / 1e6);
}

} // namespace TestbedBbr
} // namespace HttpFilters
} // namespace Extensions
} // namespace Envoy
