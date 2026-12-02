# Version — benchmark_runner

| Version | Last modified (UTC) | Summary |
|---|---|---|
| 0.1.0 | 2026-10-31T00:00:00Z | Initial spec: commands, output directory, run flow. Children: config, remote_transport, remote_setup, experiment_executor, result_plotter 0.1.0 |
| 0.1.1 | 2026-10-31T00:00:00Z | Child bump: remote_transport 0.1.1 |
| 0.1.2 | 2026-11-02T00:00:00Z | Child bump: remote_setup 0.2.0 |
| 0.1.3 | 2026-11-02T00:00:00Z | Child bump: config 0.2.0. Run flow checks `threads` against the BuildManifest `thread_env` and warns when `cpu_set` cannot be applied |
| 0.1.4 | 2026-11-02T00:00:00Z | Child bump: experiment_executor 0.2.0. Output directory lists `placement.json` |
| 0.1.5 | 2026-11-02T00:00:00Z | Child bump: result_plotter 0.2.0. Output directory lists `throughput_latency.png` |
| 0.1.6 | 2026-11-02T00:00:00Z | Child bump: config 0.2.1 |
| 0.1.7 | 2026-11-02T00:00:00Z | Child bump: remote_transport 0.2.0 |
| 0.1.8 | 2026-11-02T00:00:00Z | Child bump: config 0.2.2 |
| 0.1.9 | 2026-11-02T00:00:00Z | Child bump: result_plotter 0.3.0. Output directory lists `server_counters_normalized.png` |
| 0.1.10 | 2026-11-02T00:00:00Z | Child bump: result_plotter 0.4.0. Output directory lists `throughput_latency_normalized.png` |
| 0.2.0 | 2026-11-02T00:00:00Z | Child bump: config 0.3.0 (Ingress replaces the canceller in configs) |
| 0.2.1 | 2026-11-02T00:00:00Z | Child bump: remote_setup 0.3.0 |
| 0.2.2 | 2026-11-02T00:00:00Z | Child bump: experiment_executor 0.3.0. Output directory, description, run-flow placement checks and Uses describe the Ingress and server instances |
| 0.2.3 | 2026-11-02T00:00:00Z | Child bump: result_plotter 0.5.0 |
| 0.2.4 | 2026-11-03T00:00:00Z | Child bump: config 0.4.0 (IngressPlacement) |
| 0.2.5 | 2026-11-03T00:00:00Z | Child bump: experiment_executor 0.4.0 |
| 0.2.6 | 2026-11-10T00:00:00Z | Child bump: config 0.5.0 (`n_worker_threads`) |
| 0.2.7 | 2026-11-10T00:00:00Z | Child bump: config 0.6.0 (QueueLengthLog parameters) |
| 0.2.8 | 2026-11-10T00:00:00Z | Output tree: `server_<k>.queue.csv`. Child bump: experiment_executor 0.5.0 |
| 0.2.9 | 2026-11-10T00:00:00Z | Output tree: `queue_length.png`. Child bump: result_plotter 0.6.0 |
| 0.2.10 | 2026-11-10T00:00:00Z | Child bump: config 0.7.0 (`initial_stall_ms`) |
| 0.2.11 | 2026-11-10T00:00:00Z | Child bump: config 0.8.0 (`n_waiting_requests`) |
| 0.2.12 | 2026-11-11T00:00:00Z | Child bump: config 0.9.0 (`ewma_beta`) |
| 0.2.13 | 2026-11-12T00:00:00Z | Child bump: config 0.10.0 (server workload parameters) |
| 0.2.14 | 2026-11-12T00:00:00Z | Output directory lists `ingress.forwards.csv`. Child bump: experiment_executor 0.6.0 |
| 0.2.15 | 2026-11-12T00:00:00Z | Output directory lists the forward timeline plots. Child bump: result_plotter 0.7.0 |
| 0.2.16 | 2026-11-12T00:00:00Z | Output directory lists `.html` figures and their shared script file. Child bump: result_plotter 0.8.0 |
| 0.2.17 | 2026-11-12T00:00:00Z | Child bump: experiment_executor 0.6.1 |
| 0.2.18 | 2026-11-12T00:00:00Z | Child bump: remote_setup 0.4.0 (GcTraceHook) |
| 0.2.19 | 2026-11-12T00:00:00Z | Child bump: config 0.11.0 (`gc_trace`) |
| 0.2.20 | 2026-11-12T00:00:00Z | Child bump: remote_setup 0.4.1 (MachineReady carries the GcTraceHook) |
| 0.2.21 | 2026-11-12T00:00:00Z | Run flow refuses `gc_trace` without a GcTraceHook (exit 2); output directory lists `server_<k>.gc.csv`. Child bump: experiment_executor 0.7.0 |
| 0.2.22 | 2026-11-12T00:00:00Z | Child bump: result_plotter 0.9.0 (GcOverlay) |
| 0.2.23 | 2026-11-12T00:00:00Z | Output directory lists `availability.html`. Child bump: result_plotter 0.10.0 |
| 0.2.24 | 2026-11-12T00:00:00Z | Child bump: config 0.12.0 |
| 0.2.25 | 2026-11-12T00:00:00Z | Child bump: result_plotter 0.11.0 |
| 0.2.26 | 2026-11-12T00:00:00Z | Child bump: config 0.13.0 (`retry_timeout_ms`, `max_retries`) |
| 0.2.27 | 2026-11-12T00:00:00Z | Child bump: result_plotter 0.12.0 (`lg_dropped`, `lg_copies_sent`) |
| 0.2.28 | 2026-11-12T00:00:00Z | Child bump: config 0.14.0 (`initial_stall_ms` copied to the load generator) |
| 0.2.29 | 2026-11-12T00:00:00Z | Child bump: result_plotter 0.13.0 (Availability skips StallWindowRequests) |
| 0.2.30 | 2026-11-13T00:00:00Z | Child bump: config 0.15.0 (`queue_discipline`) |
| 0.2.31 | 2026-11-18T00:00:00Z | Child bump: config 0.16.0 (LinkedSweep) |
| 0.3.0 | 2026-11-18T00:00:00Z | New subcomponent Retry Timeout (RetryTimeoutCalculator 0.1.0) and the command `bench retry-timeout` |
| 0.4.0 | 2026-11-18T00:00:00Z | Retry Timeout 0.2.0: `bench retry-timeout --eta` and new command `bench stable-eta` |
| 0.4.1 | 2026-11-18T00:00:00Z | Child bump: retry_timeout 0.3.0 (Convergence, Lean proofs) |
| 0.5.0 | 2026-11-19T00:00:00Z | Several server machines: Run flow opens and sets up every ServerMachine in parallel and passes the list on; Config 0.17.0 (ServerMachines) |
| 0.5.1 | 2026-11-19T00:00:00Z | Child bump: experiment_executor 0.8.0 (server instances across ServerMachines) |
| 0.6.0 | 2026-11-19T00:00:00Z | Child bump: config 0.18.0 (FreezeTarget) |
| 0.6.1 | 2026-11-19T00:00:00Z | Child bump: experiment_executor 0.9.0 (FreezeTarget) |
| 0.7.0 | 2026-11-20T00:00:00Z | Child bump: config 0.19.0 (heartbeat parameters) |
| 0.7.1 | 2026-11-20T00:00:00Z | Output directory lists `ingress.liveness.csv`. Child bump: experiment_executor 0.10.0 |
| 0.7.2 | 2026-11-20T00:00:00Z | Child bump: result_plotter 0.14.0 (FigurePage full width, legend below) |
| 0.7.3 | 2026-11-20T00:00:00Z | Child bump: result_plotter 0.15.0 (ForwardLog with appended columns) |
| 0.8.0 | 2026-11-20T00:00:00Z | Output directory lists `start_slack.html`. Child bump: result_plotter 0.16.0 |
| 0.8.1 | 2026-11-20T00:00:00Z | Child bump: config 0.20.0 (`slo_cancel`, `drain_timeout_ms`) |
| 0.8.2 | 2026-11-20T00:00:00Z | Child bump: experiment_executor 0.11.0 (timeout covers the DrainDeadline) |
| 0.8.3 | 2026-11-20T00:00:00Z | Child bump: result_plotter 0.17.0 (StartSlackHistogram before/after the failure) |
| 0.8.4 | 2026-11-20T00:00:00Z | Child bump: config 0.21.0 (`lb_filter`) |
| 0.9.0 | 2026-11-21T00:00:00Z | Output directory lists `ingress.picks.csv`. Child bump: experiment_executor 0.12.0 |
| 0.9.1 | 2026-11-21T00:00:00Z | Output directory lists `expected_wait.html`. Child bump: result_plotter 0.18.0 |
| 0.9.2 | 2026-11-23T00:00:00Z | Child bump: config 0.22.0 (`reject_past_deadline`) |
| 0.9.3 | 2026-11-23T00:00:00Z | Child bump: experiment_executor 0.13.0 (sum `rejected_past_deadline`) |
| 0.9.4 | 2026-11-23T00:00:00Z | Child bump: config 0.23.0 (`lb_retry_policy`, `lb_max_retries`) |
| 0.9.5 | 2026-11-23T00:00:00Z | Child bump: config 0.24.0 (`lb_retry_timeout_ms`) |
| 0.9.6 | 2026-11-23T00:00:00Z | Child bump: config 0.25.0 (`lb_retry_anxiety_ratio`) |
| 0.10.0 | 2026-11-24T00:00:00Z | Child bump: result_plotter 0.19.0 (1 s availability windows) |
| 0.10.1 | 2026-11-24T00:00:00Z | Child bump: config 0.26.0 (`lb_retry_late_factor`) |
| 0.11.0 | 2026-11-24T00:00:00Z | Child bump: result_plotter 0.20.0 (log unavailability axis) |
| 0.12.0 | 2026-11-24T00:00:00Z | Child bump: result_plotter 0.21.0 (linear availability axis again) |
| 0.13.0 | 2026-11-24T00:00:00Z | Child bump: result_plotter 0.22.0 (availability by send time) |
| 0.14.0 | 2026-11-24T00:00:00Z | Child bump: result_plotter 0.23.0 (EstimateErrorHistogram) |
| 0.14.1 | 2026-11-24T00:00:00Z | Child bump: result_plotter 0.23.1 |
| 0.15.0 | 2026-11-24T00:00:00Z | Child bump: result_plotter 0.24.0 (EstimateErrorCdf) |
| 0.16.0 | 2026-11-27T00:00:00Z | Child bump: config 0.27.0 (ScenarioAssignment) |
| 0.17.0 | 2026-11-27T00:00:00Z | Output directory: `server_<k>.scenario.csv`. Child bump: experiment_executor 0.14.0 (ScenarioAssignment) |
| 0.18.0 | 2026-11-27T00:00:00Z | Child bump: config 0.28.0 (`arrival_rng`, `forward_mode`) |
| 0.19.0 | 2026-11-27T00:00:00Z | Child bump: config 0.29.0 (`lb_filter_margin`) |
| 0.20.0 | 2026-11-27T00:00:00Z | Child bump: config 0.30.0 (`lb_probe_tau_ms`) |
| 0.21.0 | 2026-11-27T00:00:00Z | Child bump: config 0.31.0 (`lb_tb_*`) |
| 0.22.0 | 2026-11-27T00:00:00Z | Child bump: config 0.32.0 (`lb_bbr_init_cwnd`) |
| 0.23.0 | 2026-11-28T00:00:00Z | Child bump: config 0.33.0 (`rate_schedule`) |
| 0.23.1 | 2026-11-28T02:57:45Z | Child bump: config 0.33.1 (two-server availability benchmark recipes) |
| 0.24.0 | 2026-11-30T00:00:00Z | Child bump: config 0.34.0 (`lb_hopeless_drop`) |
| 0.25.0 | 2026-11-30T00:00:00Z | Child bump: result_plotter 0.25.0 (CapacityBound) |
| 0.26.0 | 2026-12-01T00:00:00Z | Child bump: config 0.35.0 (OracleArgs) |
| 0.27.0 | 2026-12-01T00:00:00Z | Child bump: remote_setup 0.5.0 (ValidationBranch) |
| 0.28.0 | 2026-12-01T00:00:00Z | Child bump: config 0.36.0 (`lb_oracle_queue`) |
| 0.29.0 | 2026-12-01T00:00:00Z | Child bump: config 0.37.0 (`lb_oracle_gate`) |
| 0.30.0 | 2026-12-01T00:00:00Z | Child bump: result_plotter 0.26.0 (InflightQueuePlot) |
| 0.31.0 | 2026-12-01T00:00:00Z | Child bump: config 0.38.0 (`lb_oracle_pace`) |
| 0.32.0 | 2026-12-01T00:00:00Z | Child bumps: experiment_executor 0.15.0 (fetch the wait-queue trace), result_plotter 0.26.1 |
