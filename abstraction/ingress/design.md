# Ingress — Design

## Structure

```mermaid
flowchart LR
  C[Load-generator clients] -->|"h2c, POST /ping"| FE[Frontend: one handler per stream]
  FE -->|pick| LB[Load Balancer: lb_policy + BackendStats]
  FE -->|"publish / clear"| IM[(In-Flight Map)]
  FE -->|"forward, wait"| UP[Upstream Pool: conn per client x backend]
  LC[Load Canceller: single sender] -->|snapshot| IM
  LC -->|"DELETE /cancel, own conn per backend"| S0[server 0]
  UP --> S0
  UP --> S1[server 1 ...]
  LC --> S1
  HM[Heartbeat Monitor: reader per backend + checker] -->|"GET /heartbeat, own conn per backend"| S0
  HM --> S1
  LB -->|is_live| HM
  FE -->|"decide (LbRetry)"| RP[Retry Policy]
```

| Subcomponent | Responsibility | Spec |
|---|---|---|
| In-Flight Map | Lock-free `request_id → InFlightEntry` of the forwards in progress, any number per client | [inflight_map/description.md](inflight_map/description.md) |
| Load Balancer | LbPolicy (`pick`), BackendStats (`finish`) | [load_balancer/description.md](load_balancer/description.md) |
| Upstream Pool | One h2c connection per (client, backend), dialed once, dropped on connection error | [upstream_pool/description.md](upstream_pool/description.md) |
| Load Canceller | CancelSchedule from the first `/ping`, InFlightVictimChoice, `/cancel` on its own connection per backend | [load_canceller/description.md](load_canceller/description.md) |
| Frontend | Client connections, ForwardTask per `/ping`, reset propagation, StartOnce | [frontend/description.md](frontend/description.md) |
| Heartbeat Monitor | HeartbeatReader per backend, BackendLiveness (`is_live`), LivenessLog; off when `heartbeat_timeout_ms = 0` | [heartbeat_monitor/description.md](heartbeat_monitor/description.md) |
| Retry Policy | RetryPolicy `decide` for LbRetries, RetryPolicyRegistry; `none` never retries, `timeout` mimics the client RetryTimer | [retry_policy/description.md](retry_policy/description.md) |

## Shared state

One of each per process, created at startup and never replaced:

| State | Owner | Shared with |
|---|---|---|
| `config: IngressConfig` | Startup | everyone, read only |
| `inflight: InFlightMap`, with client ids bounded by `num_clients` | In-Flight Map | Frontend (publish, clear), Load Canceller (snapshot) |
| `stats: array[B] of BackendStats` | Load Balancer | Frontend (outcomes), Shutdown (summary) |
| ForwardLog | Load Balancer | Frontend (one append per `finish`), Shutdown (`forwards.csv`) |
| PickLog | Load Balancer | Frontend (`B` appends per `pick`), Shutdown (`picks.csv`) |
| `run_start` | set once, by the first `/ping` | Load Canceller (time base) |
| `monitor: HeartbeatMonitor` or none | Heartbeat Monitor | Load Balancer (`is_live`), Retry Policy (`is_live`, through `attach`), Shutdown (`liveness.csv`) |
| `retry_policy: RetryPolicy` | Retry Policy, built by `retry_policy_new` at startup, then `retry_policy.attach(retry_policy, is_live)` (optional) before the first request | Frontend (`decide`, `observe`), Shutdown (`stop`) |

`B` is the number of backends.

## Configuration validation

```
function validate(params):
    listen_addr parses as host:port                         else error
    backends = params.backends split on ","; each element trimmed
    1 <= len(backends) <= MAX_BACKENDS                      else error
    every backend parses as host:port                       else error "backend <i> must be host:port"
    1 <= num_clients <= MAX_CLIENTS                         else error
    lb_policy in {round_robin, least_outstanding, power_of_two, ewma, peak_ewma}  else error
    lb_filter in {none, deadline_mean, deadline_mean_per_worker, deadline_mean_queue_plus_share, deadline_mmk,
                  deadline_provisional_rtt, queue_rtprop, queue_rtprop_probe, token_bucket, bbr, oracle}   else error   # default none
    if lb_filter in {deadline_provisional_rtt, queue_rtprop, queue_rtprop_probe, token_bucket, bbr, oracle}: lb_policy == peak_ewma
                                                            else error "lb_filter <lb_filter> needs lb_policy peak_ewma"
    if lb_policy == peak_ewma: lb_filter in {none, deadline_provisional_rtt, queue_rtprop, queue_rtprop_probe, token_bucket, bbr, oracle}
                                                            else error "lb_policy peak_ewma needs lb_filter none, deadline_provisional_rtt, queue_rtprop, queue_rtprop_probe, token_bucket, bbr or oracle"
    every OptionalValue given is realized here              else error "<parameter> <value> is not supported by this implementation"
    0 <= ewma_beta <= 1 and finite                          else error "ewma_beta must be a number in [0, 1]"
    cancel_rate >= 0 and finite                             else error
    if cancel_rate > 0: duration_s > 0 and finite           else error "duration_s is required with cancel_rate > 0"
    seed parses as u64                                      else error
    initial_stall_ms is an integer >= 0                     else error
    heartbeat_timeout_ms is an integer >= 0                 else error "heartbeat_timeout_ms must be an integer >= 0"
    lb_retry_policy names a RetryPolicy (retry_policy_new)  else error             # default none
    forward_mode in {relay, hedge}                           else error             # default relay; hedge is an OptionalValue
    lb_max_retries is an integer in 0 ..= 2^32-1             else error             # default 0
    lb_retry_timeout_ms > 0 and finite                       else error             # default 150; lb_retry_timeout_ns = round(ms * 1e6)
    lb_retry_anxiety_ratio >= 0 and finite                   else error             # default 0.3
    lb_filter_margin >= 1 and finite                         else error "lb_filter_margin must be a finite number >= 1"   # default 1
    lb_probe_tau_ms >= 0 and finite                          else error "lb_probe_tau_ms must be a finite number >= 0"   # default 0
    lb_tb_slo_ms >= 0 and finite                             else error "lb_tb_slo_ms must be a finite number > 0"   # default 0 (unset)
    if lb_filter == token_bucket: lb_tb_slo_ms > 0           else error "lb_tb_slo_ms is required with lb_filter token_bucket"
    lb_tb_init_rate > 0 and finite                           else error "lb_tb_init_rate must be a finite number > 0"        # default 50
    lb_tb_max_tokens >= 1 and finite                         else error "lb_tb_max_tokens must be a finite number >= 1"      # default 10
    lb_tb_mult_dec > 1 and finite                            else error "lb_tb_mult_dec must be a finite number > 1"         # default 2
    lb_tb_add_inc_limit >= 1 and finite                      else error "lb_tb_add_inc_limit must be a finite number >= 1"   # default 2
    lb_tb_add_inc_frac >= 0 and finite                       else error "lb_tb_add_inc_frac must be a finite number >= 0"    # default 0.1
    0 < lb_tb_min_rate_frac <= 1                             else error "lb_tb_min_rate_frac must be a number in (0, 1]"     # default 0.1
    lb_bbr_init_cwnd is an integer in 4 ..= 2^32-1           else error "lb_bbr_init_cwnd must be an integer >= 4"          # default 10
    lb_hopeless_drop is exactly "true" or "false"            else error "lb_hopeless_drop must be true or false"           # default false
    if lb_hopeless_drop: lb_filter in {deadline_provisional_rtt, queue_rtprop, queue_rtprop_probe, bbr, oracle}
                                                             else error "lb_hopeless_drop true needs lb_filter deadline_provisional_rtt, queue_rtprop, queue_rtprop_probe, bbr or oracle"
    if lb_filter == oracle:                                  # OracleFilter (load_balancer/design.md#oraclefilter)
        lb_oracle_scenarios, lb_oracle_seed and lb_oracle_workers are given
                                                             else error "lb_filter oracle needs <parameter>"
        lb_oracle_scenarios is a JSON array of len(backends) objects, each a valid service_scenario
          (../server/service_scenario/design.md#servicescenario) with a stream
                                                             else error "lb_oracle_scenarios <i>: <its error>"   # or "lb_oracle_scenarios must have one scenario per backend"
        lb_oracle_seed parses as u64                         else error "lb_oracle_seed must be a u64"
        lb_oracle_workers is len(backends) integers in 1 ..= 2^32-1, comma-separated
                                                             else error "lb_oracle_workers must have one integer >= 1 per backend"
        lb_oracle_queue in {fifo, edf, ldf, edf_fit}         else error "lb_oracle_queue must be fifo, edf, ldf or edf_fit"   # default fifo
        lb_oracle_gate is an integer in 1 ..= 2^32-1        else error "lb_oracle_gate must be an integer >= 1"   # default 1
        lb_oracle_pace > 0 and finite                       else error "lb_oracle_pace must be a finite number > 0"   # default 1
    else: none of lb_oracle_scenarios, lb_oracle_seed, lb_oracle_workers, lb_oracle_queue, lb_oracle_gate, lb_oracle_pace is given
                                                             else error "<parameter> needs lb_filter oracle"
    lb_retry_late_factor >= 0 and finite                     else error             # default 10
    return IngressConfig(..., duration_ns = round(duration_s * 1e9) if cancel_rate > 0,
                         initial_stall_ns = initial_stall_ms * 1_000_000)
```

Duplicate backends are allowed: they are separate `server_id`s that happen to share an address.

## Concurrency model

- **Frontend:** every `/ping` stream is handled by its own coroutine or thread, which blocks while the backend
  works. A reader for each client connection keeps reading frames while forwards are in progress, so a client's
  `RST_STREAM` is seen at once and passed upstream.
- **Heartbeat Monitor:** one reader per backend, each blocked on its stream, and one checker on a timer. The
  Load Balancer only loads their atomic `live` flags.
- **Load Canceller:** one sender activity. Its `/cancel` responses are collected by the reader of its own
  connections, never by the sender.
- **Lock-free paths:** the In-Flight Map, the BackendStats counters and each EwmaLatency (a compare-and-swap loop)
  use only atomic operations. The Upstream Pool may lock while it creates a connection, but never while a request
  is in progress on one. The ForwardLog takes its lock only to append one record
  ([load_balancer/design.md#forwardlog](load_balancer/design.md#forwardlog)).
- If the implementation uses cooperative coroutines on one thread, nothing in the Ingress may busy-wait: every
  wait is on network I/O, a timer, or a lock held only briefly.
- **Ingress workers.** An implementation may run the Frontend on several workers (threads), each serving whole client
  connections. Only the PeakEwmaDeadline depends on them: it keeps one wait queue, retry list and scan timer per worker
  ([load_balancer/design.md#peakewmadeadline](load_balancer/design.md#peakewmadeadline)); every other structure is
  shared by all workers.

## Time base

`now()` is a monotonic clock. `run_start` is the monotonic time at which the Frontend receives the **first**
`/ping` whose body parses. The Load Canceller's schedule is measured from `run_start`, so it starts with the load
generator's traffic, not with the Ingress process. `run_end_s` in the summary is `(time of shutdown - run_start)`
in seconds, or `0` if no `/ping` was ever received.

When it sets `run_start`, the Frontend also reads the wall clock once, `run_start_unix_ns` (Unix epoch, ns). It is
only reported, in the summary, so that tools can place the Ingress's times (for example the `t_ns` of
`forwards.csv`) next to other processes' wall-clock times, such as a server's GcTrace. The Ingress never uses it
for timing. It is `0` if no `/ping` was ever received.

## Shutdown

```
procedure shutdown():                                  # on interrupt or termination signal
    stop accepting; send GOAWAY on every client connection
    deadline = now() + INGRESS_DRAIN_TIMEOUT_MS * 1e6
    wait until no forward is in progress (sum of stats[*].outstanding == 0) or now() >= deadline
    stop the Load Canceller if it is still sending, then run its drain
    retry_policy.stop(retry_policy)                         # optional: ends an observing policy's own activity
    close every upstream and canceller connection           # errors ignored
    liveness = heartbeat_monitor.monitor_stop(monitor) if monitor is not none else []
    write <output_path>.cancels.csv, <output_path>.forwards.csv, <output_path>.liveness.csv, <output_path>.picks.csv
          and <output_path>.summary.json
    exit 0
```

`forwards.csv` is the ForwardLog (`load_balancer.forward_log`) with `t_ns = end_ns - run_start` for every record,
sorted stably by `t_ns`. Every record has `end_ns >= run_start`: `run_start` is set before the first `pick`. If no
`/ping` was received, the log is empty and the file has only its header.

`picks.csv` is the PickLog (`load_balancer.pick_log`) with `t_ns = t - run_start`, sorted stably by `t_ns`; every
pick happens after `run_start` is set.

Forwards still in progress at the deadline are abandoned: their client streams are reset and they are counted in
neither `ok` nor `rejected`. The load generator finishes before the operator stops the Ingress, so in a normal run
nothing is in progress at shutdown.

## Why one upstream connection per client and backend

The server binds each connection to the client id of its first `/ping`
([../server/description.md](../server/description.md)). Giving each (client, backend) pair its own connection
keeps that rule true behind the Ingress without changing the server. A shared connection would mix client ids and
get `400`s. It also keeps each client's ServiceTime draws on that client's own connection stream, as if the client
had connected directly.

## Design specific to Envoy

Implementation: `implementation/envoy`: vendored Envoy (`envoy/`) and Nighthawk (`nighthawk/`) with the testbed's
changes, recorded in [VENDORED.md](../../implementation/envoy/VENDORED.md) ([AGENTS.md](../../AGENTS.md#vendored-code)),
built in Docker with Bazel by `implementation/envoy/build.sh` (C++ tests: `bazel test` on the targets VENDORED.md
names); Python 3 wrappers `bin/ingress.py`, `bin/loadgen.py` and `wrappers/convert.py` (tests: `cd
implementation/envoy/wrappers && python3 -B -m unittest test_convert`). Only code written or changed for the testbed
carries `Design:` tags; unchanged upstream code does not.

### Envoy choices

- Structure: one Envoy process (`envoy-static`, with the testbed's contrib extensions) configured by `bin/ingress.py`
  (`envoy_config`): one h2c listener on `listen_addr`, an HTTP connection manager with the Peak EWMA RTT filter and
  the router, one static cluster of `backends` with the `peak_ewma` or `peak_ewma_deadline` load-balancing policy.
- Configuration validation: `bin/ingress.py` `validate` follows the spec's order, then rejects what Envoy does not
  realize with `<parameter> <value> is not supported by this implementation` (exit 2).
- Concurrency model: Envoy's worker threads (`--concurrency`, from the ProcessPlacement's `GOMAXPROCS`); each client
  connection is served by one worker. These are the Ingress workers of the PeakEwmaDeadline.
- Time base and Shutdown: the wrapper stops Envoy on SIGINT/SIGTERM, then builds `forwards.csv` and `summary.json`
  from Envoy's access logs (`convert.write_forwards`, `convert.ingress_summary`), with times relative to the first
  request (ForwardLogFromAccessLog).
- One upstream connection per client and backend: `connection_pool_per_downstream_connection` on the cluster.

### Not traced

| Design subsection | Reason |
|---|---|
| [Shared state](#shared-state) | unchanged upstream code: Envoy's cluster host set and per-host stats, shared by its workers (`envoy/source/common/upstream/`) |

### Traceability

Generated from the `Design:` tags in the testbed's code under `implementation/envoy` by `implementation/spec_tools/tracegen.py` (see `AGENTS.md`). Each link points at the first code line after the tag.
Regenerate from the repository root with `python3 implementation/spec_tools/tracegen.py --lang Envoy --impl implementation/envoy --ext .cc --ext .h --comment // --ext .py:# --write`.

<!-- trace:begin -->
| Design subsection | Implementation (file:line) |
|---|---|
| [Structure](#structure) | [ingress.py:409](../../implementation/envoy/bin/ingress.py#L409) |
| [Shared state](#shared-state) | not traced |
| [Configuration validation](#configuration-validation) | [ingress.py:71](../../implementation/envoy/bin/ingress.py#L71), [ingress.py:191](../../implementation/envoy/bin/ingress.py#L191), [test_ingress.py:31](../../implementation/envoy/wrappers/test_ingress.py#L31), [test_ingress.py:70](../../implementation/envoy/wrappers/test_ingress.py#L70), [test_ingress.py:97](../../implementation/envoy/wrappers/test_ingress.py#L97), [test_ingress.py:125](../../implementation/envoy/wrappers/test_ingress.py#L125), [test_ingress.py:152](../../implementation/envoy/wrappers/test_ingress.py#L152), [test_ingress.py:184](../../implementation/envoy/wrappers/test_ingress.py#L184) |
| [Concurrency model](#concurrency-model) | [ingress.py:529](../../implementation/envoy/bin/ingress.py#L529) |
| [Time base](#time-base) | [convert.py:136](../../implementation/envoy/wrappers/convert.py#L136) |
| [Shutdown](#shutdown) | [ingress.py:540](../../implementation/envoy/bin/ingress.py#L540), [convert.py:174](../../implementation/envoy/wrappers/convert.py#L174) |
| [Why one upstream connection per client and backend](#why-one-upstream-connection-per-client-and-backend) | [ingress.py:420](../../implementation/envoy/bin/ingress.py#L420) |
<!-- trace:end -->
