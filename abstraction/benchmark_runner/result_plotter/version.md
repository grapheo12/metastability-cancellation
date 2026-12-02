# Version — benchmark_runner/result_plotter

| Version | Last modified (UTC) | Summary |
|---|---|---|
| 0.1.0 | 2026-10-31T00:00:00Z | Initial spec: PointTable columns, SweepPlots figures and layout |
| 0.2.0 | 2026-11-02T00:00:00Z | ThroughputLatencyPlot: new figure `throughput_latency` (x = `lg_goodput`, e2e p50/p99/p999 on log y, points joined in swept order). FIGURES table gains an x column |
| 0.3.0 | 2026-11-02T00:00:00Z | New figure `server_counters_normalized`: each CancelCounter divided by `cx_sent`, linear 0 to 1 |
| 0.4.0 | 2026-11-02T00:00:00Z | PointTable column `cx_offered_fraction` (CancelOfferedFraction). New figure `throughput_latency_normalized`: goodput / (1 - cx_offered_fraction) on x |
| 0.5.0 | 2026-11-02T00:00:00Z | Canceller columns read `ingress.summary.json` (older runs: `canceller.summary.json`); CancelOfferedFraction reads `ingress_args` (cancel_rate 0 if unset). New column `lb_imbalance` (LbImbalance) |
| 0.6.0 | 2026-11-10T00:00:00Z | QueueLengthPlot (`queue_length.png`): per-point WorkQueue length over time, instances summed by row index, one line per done point, worked example and edge cases |
| 0.7.0 | 2026-11-12T00:00:00Z | ForwardTimelinePlots (`forward_latency`, `ewma_latency`, per backend when B > 1): median and p99 per 20 ms bin from `ingress.forwards.csv`, one line per done point; worked example and edge cases |
| 0.8.0 | 2026-11-12T00:00:00Z | Every figure is an interactive FigurePage `plots/<name>.html` (offline, legend toggles, zoom, hover; log y only when all y > 0) instead of a `.png` |
| 0.9.0 | 2026-11-12T00:00:00Z | GcOverlay: `forward_latency` figures mark each GcEvent of their backend (from `server_<k>.gc.csv`, aligned with the Ingress's `run_start_unix_ns`) as a vertical line in the point's color and legend group; worked example |
| 0.10.0 | 2026-11-12T00:00:00Z | AvailabilityPlot (`availability.html`): per 20 ms window of `end_ns`, ok-under-SLO (from send) over finished requests from `loadgen.requests.csv`, with the GcOverlay; GcOverlay generalized to an instance list and a time origin; worked example |
| 0.11.0 | 2026-11-12T00:00:00Z | AvailabilityPlot windows are `AVAILABILITY_WINDOW_MS = 200` ms (were the 20 ms forward bins); worked example rescaled |
| 0.12.0 | 2026-11-12T00:00:00Z | PointTable columns `lg_dropped` and `lg_copies_sent`; `outcomes` figure plots `lg_dropped / lg_scheduled`; Availability counts `dropped` as finished and one row per logical request |
| 0.13.0 | 2026-11-12T00:00:00Z | AvailabilityPlot skips StallWindowRequests (`in_stall_window = 1`); CSVs without the column are read as before |
| 0.14.0 | 2026-11-20T00:00:00Z | FigurePage layout: full browser-window width (resizes with it), height `FIGURE_HEIGHT_PX = 600`, horizontal legend below the subplots (was about 600 px per subplot column, legend on the right) |
| 0.15.0 | 2026-11-20T00:00:00Z | `read_forward_log` reads the first five ForwardLog columns and ignores later ones (`exec_ns`, `ewma_exec_ns`); a line needs at least 5 fields |
| 0.16.0 | 2026-11-20T00:00:00Z | StartSlackHistogram (`start_slack.html`): per done point, the fraction of `start_slack_ns` samples per 100 ms bin (floor), empty bins between the extremes at 0, dashed line at the deadline; worked example |
| 0.17.0 | 2026-11-20T00:00:00Z | StartSlackHistogram: with a FailureTime (`freeze_after_ms` from `params.json`), two more subplots, requests first sent before and after it; `read_start_slacks` keeps `send_ns`; split worked example |
| 0.18.0 | 2026-11-21T00:00:00Z | ExpectedWaitPlot (`expected_wait.html`): per backend subplot, `(outstanding + 1) × EwmaExecTime` from the PickLog, mean per 200 ms, one line per point, dashed SLO line; worked example |
| 0.19.0 | 2026-11-24T00:00:00Z | AvailabilityPlot: `AVAILABILITY_WINDOW_MS` 200 → 1000 (1 s windows, centred at 0.5, 1.5, … s); rationale and worked example updated |
| 0.20.0 | 2026-11-24T00:00:00Z | AvailabilityPlot: y is unavailability (1 − availability) on a log axis from `UNAVAILABILITY_FLOOR = 10^-4` to 1 (windows without failures drawn at the floor); `unavailability_y`; worked example column |
| 0.21.0 | 2026-11-24T00:00:00Z | AvailabilityPlot back to linear availability, 0 to 1 (reverts 0.20.0's log unavailability axis) |
| 0.22.0 | 2026-11-24T00:00:00Z | AvailabilityPlot groups requests by send time (`send_ns div W`) instead of finish time, so a stuck or late request counts when it was sent; worked example updated |
| 0.23.0 | 2026-11-24T00:00:00Z | EstimateErrorHistogram (`estimate_error.html`): EstimateError of ok forwards from `forwards.csv` `estimate_ns`, bins floor(err × 10) over the full range, split by pick time at the FailureTime; worked example |
| 0.23.1 | 2026-11-24T00:00:00Z | EstimateErrorHistogram text and x label follow the EstimatedFinish `/ k` |
| 0.24.0 | 2026-11-24T00:00:00Z | EstimateErrorHistogram becomes the EstimateErrorCdf: `estimate_error.html` draws each subplot's sorted EstimateErrors as a step CDF (`(err_i, i/n)`) instead of 0.1-wide bins; worked example |
| 0.25.0 | 2026-11-30T00:00:00Z | CapacityBound: per point, min(1, servers' capacity / offered rate) as a step function from the ServiceScenario timelines, WorkerFreeze and RateSchedule; drawn dashed in the AvailabilityPlot; worked example |
| 0.26.0 | 2026-12-01T00:00:00Z | InflightQueuePlot (`inflight_queue.html`): per point, the Ingress's attempts in flight at each backend (ForwardLog) and requests waiting in its queue (wait-queue trace), as exact step functions; worked example |
| 0.26.1 | 2026-12-01T00:00:00Z | InflightQueuePlot: notes that the Experiment Executor fetches the wait-queue trace |
