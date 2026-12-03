# HTTP/2 Cancellation Testbed — API

The system ships as three programs: **server**, **loadgen** and **ingress**. Each takes parameters
on the command line as `--<parameter_name> <value>`. Invalid or missing required parameters make the
program exit with a non-zero status and a one-line error message, before any network activity.

An implementation need not realize every parameter value. A value it does not realize, or a configuration that
needs a part it does not realize (for example `cancel_rate > 0` without a LoadCanceller), is rejected like an invalid
value, before any network activity, with the one-line error `<parameter> <value> is not supported by this
implementation`; it is never run as some other value. Each implementation lists what it does not realize in its
`Design specific to <Impl>` sections. A value marked **OptionalValue** is one that some implementation of this
repository does not realize.

A fourth program, **bench** (the Benchmark Runner), runs on an operator machine and drives the other
three on remote machines. Its interface is in [Benchmark runner](#benchmark-runner).

## Server parameters

| Parameter | Type / unit | Default | Meaning |
|---|---|---|---|
| `listen_addr` | `host:port` | `0.0.0.0:8080` | Address to accept connections on |
| `workload` | `cpu_burn` \| `message_buffer` \| `sleep` \| `sleep_constant` | `cpu_burn` | The ServerWorkload. `cpu_burn`: each `/ping` burns its ServiceTime. `sleep`: each `/ping` sleeps its ServiceTime in 20 ms quanta, using no CPU ([server/sleeper/design.md](server/sleeper/design.md#quantumsleep)). `sleep_constant`: as `sleep`, but every ServiceTime is the ConstantServiceTime `1/response_rate` s ([server/ping_handler/design.md](server/ping_handler/design.md#constantservicetime)). `message_buffer`: each `/ping` writes `n_messages_per_request` new messages into the MessageBuffer ([server/design.md](server/design.md#why-a-messagebuffer-workload)) |
| `response_rate` | float, requests/s, `> 0` | required when `workload` is `cpu_burn` or `sleep`, or `sleep_constant` without `service_scenario` | Rate of the exponential ServiceTime. Mean CPU time (or sleep time) per request is `1/response_rate` s; with `sleep_constant`, every request sleeps exactly `1/response_rate` s |
| `response_bytes` | integer, bytes, `>= 115` | required | Exact byte length of every `/ping` response body (`202` and `503`) |
| `cancel_mode` | `ignore` \| `cooperative` | `cooperative` | `ignore`: never cancel work (RST and `/cancel` both ignored). `cooperative`: stop work on RST or on a matching `/cancel` |
| `cancel_check_interval_us` | integer, µs, `>= 1` | `50` | How often CooperativeCpuBurn checks the RST flag |
| `seed` | unsigned 64-bit integer | `0` | Base seed for ServiceTime sampling |
| `n_worker_threads` | integer, `1 ..= 2^32-1` | `1` | Number of workers in the server's WorkerPool: how many `/ping` requests run at once ([server/worker_pool/design.md](server/worker_pool/design.md#workerpool)) |
| `heartbeat_interval_ms` | integer, ms, `>= 1` | `500` | Time between two HeartbeatLines on each `GET /heartbeat` stream. The server stops writing them once its WorkerFreeze has started ([server/heartbeat/design.md](server/heartbeat/design.md#heartbeatsender)) |
| `initial_stall_ms` | integer, ms, `>= 0` | `1000` | StallGate: after the first admitted `/ping`, the server queues requests but runs none for this long, to build a backlog. `0`: no stall ([server/worker_pool/design.md](server/worker_pool/design.md#stallgate)) |
| `freeze_after_ms` | integer, ms, `>= 1`, or empty | empty | WorkerFreeze: this long after the first admitted `/ping`, every worker stops for good, in the middle of a request too. The process stays up: it still admits and queues `/ping`, answers `/cancel` and logs the queue. Empty: never ([server/worker_pool/design.md](server/worker_pool/design.md#workerfreeze)) |
| `reject_past_deadline` | `true` \| `false` | `false` | PastDeadlineRejection: a worker that pops a `/ping` whose RequestDeadline has passed answers `503` instead of running it; checked once at the pop, never while running ([server/ping_handler/design.md](server/ping_handler/design.md#pastdeadlinerejection)) |
| `queue_discipline` | `fifo` \| `edf` | `fifo` | QueueDiscipline of the WorkQueue. `fifo`: `/ping`s start in the order they were admitted. `edf`: EarliestDeadlineFirst, the queued `/ping` with the earliest RequestDeadline starts first (ties and deadline-less requests in admission order) ([server/worker_pool/design.md](server/worker_pool/design.md#earliestdeadlinefirst)) |
| `queue_log_path` | path, or empty | empty | Where to write the QueueLengthLog CSV. Empty: no log ([server/api.md#queuelengthlog-output](server/api.md#queuelengthlog-output)) |
| `queue_sample_interval_ms` | integer, ms, `>= 1` | `10` | Time between two QueueLengthLog samples. Ignored when `queue_log_path` is empty |
| `window_size` | integer, `1 ..= 2^32-1` | `200000` | Number of messages in the MessageBuffer, all created before the server listens. Used only by `message_buffer` ([server/message_buffer/design.md](server/message_buffer/design.md#messagebuffer)) |
| `n_gc_binary_tree_size` | integer, `1 ..= 65536` | `15` | Nodes in every message's MessageTree (a random binary tree). Used only by `message_buffer` ([server/message_buffer/design.md](server/message_buffer/design.md#messagetree)) |
| `n_messages_per_request` | integer, `>= 1` | `50` | Messages each `/ping` creates and writes. Used only by `message_buffer` ([server/ping_handler/design.md](server/ping_handler/design.md#messagework)) |
| `service_scenario` | JSON string, or empty; only with `workload = sleep_constant` | empty | The server's ServiceScenario: ScenarioStates (`service_us` or `stall`) and a ScenarioSchedule or a MarkovSchedule; replaces `response_rate`. Empty: none ([server/service_scenario/design.md](server/service_scenario/design.md#servicescenario)) |
| `scenario_log_path` | path, or empty | empty | Where the server writes its ScenarioLog (`t_ns,unix_ns,state`, one row per change of ScenarioState); empty: none ([server/service_scenario/design.md](server/service_scenario/design.md#scenariolog)) |

The server runs until it receives an interrupt or termination signal. On shutdown it prints its
CancelCounters ([Server outputs](#server-outputs)).

## Load generator parameters

| Parameter | Type / unit | Default | Meaning |
|---|---|---|---|
| `target` | `host:port` | `127.0.0.1:8080` | Server address, or an Ingress address (the wire contract is the same) |
| `num_clients` (`N`) | integer, `1 ..= 2^32-1` | required | Number of simulated clients. Each gets its own connection |
| `global_rate` | float, requests/s, `> 0` | required | Total offered rate. Each client's arrival rate is `global_rate / N` |
| `request_bytes` | integer, bytes, `>= 76` | required | Exact byte length of every `/ping` request body (a PingRequestBody) |
| `slo_ms` | float, ms, `> 0` | required | A request is available only if fully answered `ok` within `slo_ms` of its first send. With `slo_cancel = true` a request not answered by then is cancelled, with every RequestCopy ([load_generator/client/design.md](load_generator/client/design.md#slocancellation)) |
| `slo_cancel` | `true` \| `false` | `true` | SLOCancellation on or off. `false`: requests are never cancelled at the SLO; a late answer is recorded `ok` and counts against Availability; requests still outstanding `drain_timeout_ms` after the active phase are cancelled ([load_generator/run_controller/design.md](load_generator/run_controller/design.md#drainphase)) |
| `drain_timeout_ms` | integer, ms, `> 0` | `10000` | With `slo_cancel = false`, how long after `duration_s` outstanding requests may still finish before the DrainDeadline cancels them. Unused when `slo_cancel = true` |
| `duration_s` | float, s, `> 0` | required | Length of the active phase. No request is sent at or after this time |
| `seed` | unsigned 64-bit integer | `0` | Base seed for arrival sampling |
| `arrival_rng` | `sampling` \| `native` (OptionalValue) | `sampling` | ArrivalRng: the testbed's sampling streams, the same schedule in every implementation for one `seed`, or the implementation's own generator seeded `seed + client index`, reproducible only within that implementation ([load_generator/client/design.md](load_generator/client/design.md#arrivalrng)) |
| `rate_schedule` | string `start_s:rate,...`; empty: off | empty | RateSchedule: the total offered rate is `rate` requests/s from second `start_s` until the next step (the first step starts at 0); each client's arrivals become a piecewise Poisson process at `rate / N`. Replaces `global_rate` for arrivals; `global_rate` stays required ([load_generator/client/design.md](load_generator/client/design.md#rateschedule)) |
| `n_waiting_requests` | integer, `1 ..= MAX_WAITING_REQUESTS` (`1000`) | `100` | Most requests one client keeps outstanding at once. An arrival that comes due at the cap waits for a slot. `1` is a closed loop ([load_generator/client/design.md](load_generator/client/design.md#semiopenloopclient)) |
| `retry_timeout_ms` | float, ms, `> 0` | `150` | RetryTimer of each RequestCopy, from that copy's send. When it fires the client sends the next RequestCopy. The last copy has no RetryTimer and waits for its answer or the SLO ([load_generator/client/design.md](load_generator/client/design.md#retrytimer)) |
| `max_retries` | integer, `>= 0`, with `n_waiting_requests × (1 + max_retries) <= MAX_WAITING_REQUESTS` | `1` | RequestCopies sent after the first. `0` disables retries |
| `initial_stall_ms` | integer, ms, `>= 0`, `< duration_s × 1000` | `1000` | StallWindow: a request first sent within this long of the load generator's start never retries and is left out of every count, rate, latency statistic and Availability (its row is flagged). The BenchmarkRunner copies `server.initial_stall_ms` here. `0`: no window ([load_generator/client/design.md](load_generator/client/design.md#stallwindow)) |
| `output_path` | path prefix | `results` | Outputs go to `<output_path>.requests.csv` and `<output_path>.summary.json` |

The minimum body sizes, 76 bytes for a request and 42 for a response, come from
[protocol/design.md](protocol/design.md#minimum-body-size).

## Ingress parameters

| Parameter | Type / unit | Default | Meaning |
|---|---|---|---|
| `listen_addr` | `host:port` | `0.0.0.0:9090` | Address the Frontend accepts client connections on |
| `backends` | comma-separated list of `host:port`, at least 1, at most `MAX_BACKENDS` | required | The server instances. A backend's `server_id` is its 0-based position in this list |
| `num_clients` (`N`) | integer, `1 ..= MAX_CLIENTS` | required | Number of load-generator clients. Client ids must be `< N`. Bounds the InFlightMap key space |
| `lb_policy` | `round_robin` \| `least_outstanding` \| `power_of_two` \| `ewma` \| `peak_ewma` (OptionalValue) | `least_outstanding` | The LoadBalancer policy; `peak_ewma`: Power of Two Choices on a time-weighted RTT average times the load ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#peakewmacost)) |
| `lb_filter` | `none` \| `deadline_mean` \| `deadline_mean_per_worker` \| `deadline_mean_queue_plus_share` \| `deadline_mmk` \| `deadline_provisional_rtt` \| `queue_rtprop` \| `queue_rtprop_probe` \| `token_bucket` \| `bbr` \| `oracle` (OptionalValue) | `none` | DeadlineFilter: send a request only to backends expected to reach it before its RequestDeadline; otherwise it waits (FilterWaitQueue) and is dropped with `503` once its deadline passes ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#deadlinefilter)); `deadline_provisional_rtt` needs `lb_policy = peak_ewma` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#peakewmadeadline)); `token_bucket` (OptionalValue, needs `lb_policy = peak_ewma`) is the TokenBucketFilter: a per-backend token bucket whose refill rate adapts by AIMD ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)); `bbr` (OptionalValue, needs `lb_policy = peak_ewma`) is the BbrFilter: Linux BBR v1 per backend, in requests, with a Cwnd and a PacingRate ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#bbrfilter)); `queue_rtprop` (OptionalValue, needs `lb_policy = peak_ewma`) is the QueueRtpropFilter: the PeakEwmaDeadline keeping backends where `(q_max + 1) ×` HostRtprop fits in the time left, `q_max` the largest QueueWaves (attempts beyond the WorkerCount, per worker) over 10 rounds ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#queuertpropfilter)); `queue_rtprop_probe` (OptionalValue, needs `lb_policy = peak_ewma`) is the QueueRtpropFilter with QueueProbe and CleanRtprop: a backend with a free worker is always kept, and its RTprop comes only from attempts that found a free worker ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#queueprobe)); `oracle` (OptionalValue, needs `lb_policy = peak_ewma`) is the OracleFilter: every request waits in one queue and the head goes to the server with a free worker and a pacing slot whose known ServiceScenario gives the least service time ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#oraclefilter)) |
| `lb_retry_policy` | `none` \| `timeout` \| `anxious` | `none` | RetryPolicy deciding when the Ingress retries a forward itself (LbRetry); `none` never retries, `timeout` retries once the newest attempt has run `lb_retry_timeout_ms`, `anxious` once moving it is expected to finish `lb_retry_anxiety_ratio` sooner ([ingress/retry_policy/design.md](ingress/retry_policy/design.md#retrypolicyregistry)) |
| `forward_mode` | `relay` \| `hedge` (OptionalValue) | `relay` | `relay`: the newest attempt's answer counts; `hedge`: the first answer wins and the other attempts are reset (HedgedForwarding, [ingress/frontend/design.md](ingress/frontend/design.md#hedgedforwarding)) |
| `lb_max_retries` | integer, `>= 0` | `0` | Most LbRetries per client stream at the Ingress; `0`: none ([ingress/retry_policy/design.md](ingress/retry_policy/design.md#retrypolicy)) |
| `lb_retry_timeout_ms` | float, ms, `> 0` | `150` | `timeout` RetryPolicy delay, from the attempt's `pick` (mimics the client's `retry_timeout_ms`) ([ingress/retry_policy/design.md](ingress/retry_policy/design.md#retrypolicyregistry)) |
| `lb_filter_margin` | float, `>= 1`, finite | `1` | FilterMargin `γ` of the PeakEwmaDeadline: a backend is refused when `γ ×` its ProvisionalCurrentRtt exceeds the request's time left; `1` is the plain test. Used only by `lb_filter = deadline_provisional_rtt`, validated always ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#peakewmadeadline)) |
| `lb_probe_tau_ms` | float, ms, `>= 0`, finite | `0` | FilterProbe `τ`: a backend the PeakEwmaDeadline refuses still gets the request with probability `1 − e^(−Δt/τ)` if it has nothing pending, Δt the time since it last got one; `0` turns probing off. Used only by `lb_filter = deadline_provisional_rtt`, validated always ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#filterprobe)) |
| `lb_tb_slo_ms` | float, ms, `> 0`, finite; required with `lb_filter = token_bucket` | `0` (unset) | TokenRate: the SLO an answered attempt's latency is judged against. Validated always (`0` or finite `> 0`), used only by `lb_filter = token_bucket` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)) |
| `lb_tb_init_rate` | float, tokens/s, `> 0`, finite | `50` | TokenRate `init_r`: every backend's refill rate at start ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)) |
| `lb_tb_max_tokens` | float, tokens, `>= 1`, finite | `10` | TokenBucket capacity `max_tokens` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)) |
| `lb_tb_mult_dec` | float, `> 1`, finite | `2` | TokenRate `mult_dec_const`: a slow answer, or an attempt still pending after `lb_tb_slo_ms` (StuckAttempt), sets `r = r / mult_dec`, at most once per `lb_tb_slo_ms` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)) |
| `lb_tb_add_inc_limit` | float, `>= 1`, finite | `2` | TokenRate `add_inc_limit`: an answer faster than `lb_tb_slo_ms / add_inc_limit` raises `r`, at most once per `lb_tb_slo_ms` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)) |
| `lb_tb_add_inc_frac` | float, `>= 0`, finite | `0.1` | TokenRate `add_inc_const = lb_tb_add_inc_frac × init_r`, added per fast answer, at most once per `lb_tb_slo_ms` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)) |
| `lb_tb_min_rate_frac` | float, `0 < x <= 1`, finite | `0.1` | TokenRate floor `r_min = lb_tb_min_rate_frac × init_r` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#tokenbucketfilter)) |
| `lb_bbr_init_cwnd` | u32, attempts, `>= 4` | `10` | BbrFilter initial Cwnd of every backend (Linux `TCP_INIT_CWND`). Validated always, used only by `lb_filter = bbr` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#bbrfilter)) |
| `lb_hopeless_drop` | `true` \| `false` | `false` | HopelessDrop: a waiting first attempt whose time left is below every backend's RTprop is answered `503` at once. `true` needs `lb_filter` `deadline_provisional_rtt`, `queue_rtprop`, `queue_rtprop_probe`, `bbr` or `oracle` (then the OracleHopeless) ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#hopelessdrop)) |
| `lb_oracle_scenarios` | JSON array of ServiceScenario objects, one per backend in `backends` order, each with its `stream` | none | The OracleFilter's ScenarioMirrors: what each server was given as `service_scenario`. Required with `lb_filter = oracle`, rejected otherwise ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#scenariomirror)) |
| `lb_oracle_seed` | u64 | none | The servers' `seed`, for MarkovSchedule draws. Required with `lb_filter = oracle`, rejected otherwise ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#scenariomirror)) |
| `lb_oracle_workers` | comma-separated u32 `>= 1`, one per backend | none | Each server's `n_worker_threads` (`k`). Required with `lb_filter = oracle`, rejected otherwise ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#oraclefilter)) |
| `lb_oracle_queue` | `fifo` \| `edf` \| `ldf` \| `edf_fit` | `fifo` | The OracleQueue's order: arrival, earliest RequestDeadline first (OracleEdf), a window of `Σ k` entries ordered by most time left first in front of a FIFO (OracleLdf), or earliest RequestDeadline first sending the first entry some eligible server fits, never stalling (OracleEdfFit). Only with `lb_filter = oracle` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#oraclefilter)) |
| `lb_oracle_gate` | integer `1 ..= 2^32-1` | `1` | OracleGate `g`: a server is sent requests only while `inflight < g × k`. Only with `lb_filter = oracle` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#oraclefilter)) |
| `lb_oracle_pace` | finite number `> 0` | `1` | OraclePace `p`: a server is sent at most one request per `service_time / (p × k)`, i.e. at `p` times its current service rate. Only with `lb_filter = oracle` ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#oraclefilter)) |
| `lb_retry_late_factor` | float, `>= 0` | `10` | `anxious` RetryPolicy's late factor `beta`: ExpectedLate is CurrentExpFinish `> beta ×` time left ([ingress/retry_policy/design.md](ingress/retry_policy/design.md#anxious)) |
| `lb_retry_anxiety_ratio` | float, `>= 0` | `0.3` | `anxious` RetryPolicy's anxiety ratio `alpha` ([ingress/retry_policy/design.md](ingress/retry_policy/design.md#anxious)) |
| `ewma_beta` | float, `0 <= ewma_beta <= 1` | `0.7` | Weight of the old value in each EwmaLatency update; used by `lb_policy = ewma`, validated always ([ingress/load_balancer/design.md](ingress/load_balancer/design.md#ewmalatency)) |
| `cancel_rate` | float, cancels/s, `>= 0` | `0` | Rate of the LoadCanceller's Poisson process. `0` disables the LoadCanceller |
| `duration_s` | float, s, `> 0` | required if `cancel_rate > 0`, else ignored | Length of the LoadCanceller's sending phase |
| `initial_stall_ms` | integer, ms, `>= 0` | `1000` | The LoadCanceller schedules no cancel earlier than this after the Ingress's first `/ping`; sending still ends at `duration_s`. `0`: no stall ([ingress/load_canceller/design.md](ingress/load_canceller/design.md#cancelschedule)) |
| `heartbeat_timeout_ms` | integer, ms, `>= 0` | `0` | A backend with no HeartbeatLine for this long gets no new requests, until its next one. `0`: off ([ingress/heartbeat_monitor/design.md](ingress/heartbeat_monitor/design.md#backendliveness)) |
| `seed` | unsigned 64-bit integer | `0` | Base seed for the LoadBalancer's and the LoadCanceller's random choices |
| `output_path` | path prefix | `ingress` | Outputs go to `<output_path>.cancels.csv`, `<output_path>.forwards.csv`, `<output_path>.liveness.csv` and `<output_path>.summary.json` |

The Ingress's constants, outputs and lifecycle are in [ingress/api.md](ingress/api.md).

## Wire contract: `/ping`

Transport is HTTP/2 over cleartext TCP with prior knowledge (h2c, no HTTP/1.1 upgrade). Full
details are in [protocol/api.md](protocol/api.md).

- **Concurrent streams.** A client keeps up to `n_waiting_requests × (1 + max_retries)` streams of unresolved
  requests open on its connection (each request may have every RequestCopy open). Every program
  that accepts `/ping` connections (the server and the Ingress) must advertise
  `SETTINGS_MAX_CONCURRENT_STREAMS >= MAX_WAITING_REQUESTS` (`1000`), and the Ingress's upstream connections carry
  the same streams on to the servers. Otherwise the HTTP/2 layer would hold back streams, delaying sends without
  the client knowing.

- **Request:** `POST /ping`, `content-type: application/json`, body is a PingRequestBody of exactly
  `request_bytes` bytes carrying the RequestId and the RequestDeadline
  ([protocol/design.md](protocol/design.md#pingrequestbody)). A body without a valid deadline is still accepted.
  A load-generator client also sends the deadline as the header `x-request-deadline`
  ([protocol/design.md](protocol/design.md#requestdeadlineheader)); an Ingress relays it and a server ignores it.
- **Response:** status `202` (completed) or `503` (cancelled by `/cancel`), `content-type:
  application/json`, body is a PaddedJsonBody of exactly `response_bytes` bytes echoing the same
  RequestId and carrying the server's ExecReport: the ExecutionTime `exec_ns` and the StartSlack `start_slack_ns`
  ([protocol/design.md](protocol/design.md#execreport)). A server also sends the header `x-worker-threads`, its
  `n_worker_threads` ([protocol/design.md](protocol/design.md#workercount)).
- **Other routes:** a method other than `POST` on `/ping` returns `405`. Any path other than `/ping`,
  `/cancel` and `/heartbeat` returns `404`. A body that cannot be parsed, or a RequestId whose client id differs
  from the one this connection is bound to, returns `400`. These responses have an empty body.
- **Client cancellation:** the client cancels with `RST_STREAM` using error code `CANCEL` (0x8). The
  server writes nothing for a reset stream.

## Wire contract: `/cancel`

- **Request:** `DELETE /cancel`, `content-type: application/json`, body is a CancelBody
  `{"id":"<decimal RequestId>"}`. The client-id half must name a real client for the cancel to have
  any effect. The sequence half can be anything.
- **Response:** one of these statuses:
  - `202`: the id was recorded (or, with `cancel_mode=ignore`, accepted and thrown away). The body is a
    CancelReplyBody `{"finished":"<decimal RequestId>"}` or `{"finished":null}`, with
    `content-type: application/json`. It gives the target client's FinishedWatermark: the highest RequestId of that
    client the server has finished, with any outcome. See
    [protocol/design.md#cancelreplybody](protocol/design.md#cancelreplybody).
  - `400`: the body could not be parsed. Empty body.
  - `503`: the CancelRegistry is full. Empty body.
  - A method other than `DELETE` on `/cancel` returns `405`. Empty body.

## Wire contract: `/heartbeat`

- **Request:** `GET /heartbeat`, no body. Sent by the Ingress's Heartbeat Monitor, on its own connection to each
  backend.
- **Response:** `200`, `content-type: text/plain`, no `content-length`, then a HeartbeatStream: one HeartbeatLine
  `hb <seq>\n` every `heartbeat_interval_ms`, starting at once, until the stream is reset, the connection closes or
  the server stops ([protocol/design.md#heartbeatline](protocol/design.md#heartbeatline)). A server whose
  WorkerFreeze ([server/worker_pool/design.md](server/worker_pool/design.md#workerfreeze)) has started writes no more lines
  ([server/heartbeat/design.md](server/heartbeat/design.md#heartbeatsender)).
- A method other than `GET` on `/heartbeat` returns `405`, empty body.

## Outputs

### Server outputs
At start, before anything else, the server prints `process_start_unix_ns <u64>`, its wall-clock start
([server/api.md](server/api.md#processstart-output)). On shutdown, it prints one line to standard output:
`{"cancelled_before_processing":<u64>,"cancelled_during_processing":<u64>,"completed_before_cancel":<u64>}`.
See [server/api.md](server/api.md#cancelcounters-output). Counter semantics are in
[server/cancel_tracker/design.md#cancelcounters](server/cancel_tracker/design.md#cancelcounters).

If `queue_log_path` is set, the server also writes the QueueLengthLog there: a CSV of the WorkQueue length over
time, one row every `queue_sample_interval_ms`. See [server/api.md](server/api.md#queuelengthlog-output) and
[server/worker_pool/design.md#queuelengthlog](server/worker_pool/design.md#queuelengthlog).

### Load generator outputs
- `<output_path>.requests.csv`: one RequestRecord per scheduled arrival. Columns are in
  [load_generator/metrics/api.md](load_generator/metrics/api.md#requests-csv).
- `<output_path>.summary.json`: outcome counts, rates, latency percentiles and the wall-clock
  `run_start_unix_ns`. Fields are in
  [load_generator/metrics/api.md](load_generator/metrics/api.md#summary-json).
- Both are produced by [load_generator/metrics/design.md#collection](load_generator/metrics/design.md#collection)
  and [load_generator/metrics/design.md#summary](load_generator/metrics/design.md#summary).

### Ingress outputs
- `<output_path>.cancels.csv`: one CancelRecord per LoadCanceller arrival. Columns are in
  [ingress/load_canceller/api.md](ingress/load_canceller/api.md#output_pathcancelscsv).
- `<output_path>.forwards.csv`: one ForwardRecord per finished forward (time, backend, outcome, latency,
  EwmaLatency). Columns are in [ingress/api.md](ingress/api.md#output_pathforwardscsv).
- `<output_path>.summary.json`: LoadCanceller counts and rates, BackendStats per backend, and the wall-clock
  `run_start_unix_ns`. Fields are in
  [ingress/api.md](ingress/api.md#output_pathsummaryjson). Written at shutdown by
  [ingress/design.md#shutdown](ingress/design.md#shutdown).

## Benchmark runner

`bench <command> ...`, with commands:

| Command | Effect |
|---|---|
| `bench run <config.toml>` | Setup both machines, run every SweepPoint, then plot |
| `bench setup <config.toml>` | Setup both machines only |
| `bench plot <output_dir>` | Rebuild the PointTable and plots from a finished or partial run |
| `bench retry-timeout --workers K --mean_service_ms S [--eta E] RATE [RATE ...]` | Print the RetryTimeout of each rate from an M/M/k model, with its StableLoad and TippingLoad ([benchmark_runner/retry_timeout/api.md](benchmark_runner/retry_timeout/api.md#outputs)) |
| `bench stable-eta --workers K --mean_service_ms S RATE [RATE ...]` | Print the MaxStableEta of each rate ([benchmark_runner/retry_timeout/api.md](benchmark_runner/retry_timeout/api.md#outputs)) |

The config format is in [benchmark_runner/config/api.md](benchmark_runner/config/api.md). The output
directory layout is in [benchmark_runner/api.md](benchmark_runner/api.md#output-directory). Produced by
[benchmark_runner/design.md](benchmark_runner/design.md#run-flow).

## Exit status

The load generator exits with status `0` after writing its files, and non-zero if a connection cannot be
established at startup. The server's lifecycle is in [server/api.md#lifecycle](server/api.md#lifecycle). The
Ingress's lifecycle is in [ingress/api.md#lifecycle](ingress/api.md#lifecycle): like the server, it runs until it
is interrupted, then writes its outputs and exits `0`.

## Components

| Component | API |
|---|---|
| Protocol | [protocol/api.md](protocol/api.md) |
| Sampling | [sampling/api.md](sampling/api.md) |
| Server | [server/api.md](server/api.md) |
| Load Generator | [load_generator/api.md](load_generator/api.md) |
| Ingress | [ingress/api.md](ingress/api.md) |
| Benchmark Runner | [benchmark_runner/api.md](benchmark_runner/api.md) |
