# Version — benchmark_runner/experiment_executor

| Version | Last modified (UTC) | Summary |
|---|---|---|
| 0.1.0 | 2026-10-31T00:00:00Z | Initial spec: run_point, ServerLifecycle, ClientRun, point outputs |
| 0.2.0 | 2026-11-02T00:00:00Z | ProcessPlacement: `placement_prefix` (env thread count, taskset CPU pinning) before each program, `placement.json` per point |
| 0.3.0 | 2026-11-02T00:00:00Z | Multiple server instances (pid file and log per instance), IngressLifecycle on the client machine (started after the servers, stopped before them), ClientRun runs only the load generator against the local Ingress. BackgroundProgram shared start/stop. Outputs: ingress.*, server_<k>.out, per-instance and summed CancelCounters |
| 0.4.0 | 2026-11-03T00:00:00Z | IngressPlacement: the Ingress starts, stops and is collected on `ingress_host` (server or client machine); the load generator targets `point.loadgen_target`; leftover Ingress cleanup on both machines |
| 0.5.0 | 2026-11-10T00:00:00Z | QueueLengthLog: every server instance gets `--queue_log_path <RD>/server_<k>.queue.csv`; Point outputs fetch it, warn once if missing, never fail the point |
| 0.6.0 | 2026-11-12T00:00:00Z | Point outputs fetch `ingress.forwards.csv` (ForwardLog), warn once if missing, never fail the point |
| 0.6.1 | 2026-11-12T00:00:00Z | The missing QueueLengthLog warning names the `queue_length` figure without a file extension |
| 0.7.0 | 2026-11-12T00:00:00Z | GcEvents: with `gc_trace`, servers start behind `env <gc_trace_env>`; Point outputs turn GcTrace lines of `server_<k>.out` into `server_<k>.gc.csv` on the wall clock via the ProcessStart line (exact decimal arithmetic); warnings only; worked example |
| 0.8.0 | 2026-11-19T00:00:00Z | Several ServerMachines: `run_point` takes the list `servers`; instance `k` runs on `servers[server_hosts[k]]` at `listen_port + local_index(k)`, with its pid, logs and outputs on that machine; `stop_servers(servers, server_hosts, …)`; new `stop_leftover_servers` (every `server_<j>.pid` on a machine) replaces cleanup by `MAX_INSTANCES`, which is removed; worked example |
| 0.9.0 | 2026-11-19T00:00:00Z | FreezeTarget: `start_servers` appends `--freeze_after_ms` to the arguments of instance `point.freeze.instance` only |
| 0.10.0 | 2026-11-20T00:00:00Z | Point outputs fetch `ingress.liveness.csv` (LivenessLog); its absence is not reported |
| 0.11.0 | 2026-11-20T00:00:00Z | Load-generator timeout adds `drain_timeout_ms / 1000` when `slo_cancel = false` (DrainDeadline); worked example |
| 0.12.0 | 2026-11-21T00:00:00Z | Point outputs fetch `ingress.picks.csv` (PickLog); its absence is not reported |
| 0.13.0 | 2026-11-23T00:00:00Z | `server_counters.json` sums `rejected_past_deadline` too (COUNTER_KEYS); an absent key counts as 0; worked example |
| 0.14.0 | 2026-11-27T00:00:00Z | ScenarioAssignment: an instance with a scenario gets `--service_scenario` and `--scenario_log_path <RD>/server_<k>.scenario.csv` after the shared arguments; the ScenarioLog is fetched as `server_<k>.scenario.csv` (optional, a warning if missing) |
| 0.15.0 | 2026-12-01T00:00:00Z | collect_outputs also fetches the Ingress's wait-queue trace `ingress.peak_ewma_queue.csv` (optional, not reported when missing) for the InflightQueuePlot |
