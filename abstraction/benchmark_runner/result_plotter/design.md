# Result Plotter — Design

## PointTable

```
function build_table(output_dir):
    rows = []
    for pdir in sorted(output_dir/points/point_*):             # id order
        params = read_json(pdir/params.json)                    # skip pdir if missing
        status = "done" if exists(pdir/done) else "failed" if exists(pdir/failed) else "pending"
        row = {point: params.id, status: status} + params.swept
        for each metric column (api.md#pointrow): read it from its source file if present, else empty
        row.cx_offered_fraction = cancel_offered_fraction(params)          # CancelOfferedFraction
        row.lb_imbalance = lb_imbalance(pdir/ingress.summary.json)          # LbImbalance
        rows.append(row)
    swept_keys = keys of params.swept of the first row (they are identical for every point of a run)
    write output_dir/all_points.csv: header = columns in api order, one line per row,
        numbers in decimal (floats as shortest round-trip form), strings as is
    return rows, swept_keys
```

The table includes failed and pending points so the operator sees the whole sweep. Plots use only `done` rows.

## SweepPlots

```
function plot(output_dir):
    rows, swept_keys = build_table(output_dir)
    done = [r for r in rows if r.status == "done"]
    if done is empty: return NothingToPlot
    if swept_keys is empty: x_key = "point"; series_keys = []
    else: x_key = swept_keys[0]; series_keys = swept_keys[1:]
    x_values = distinct values of x_key over done rows:
        sorted ascending if all numeric, else in first-appearance order (categorical axis, evenly spaced)
    series = group done rows by their tuple of series_keys values, in first-appearance order
    label(series) = ", ".join(k + "=" + v for k, v in series) or "all"
    for figure in FIGURES:
        if figure.x == "time": draw_queue_length(output_dir, done, swept_keys); continue   # QueueLengthPlot
        if figure.x == "forward_time": draw_forward_timelines(output_dir, done, swept_keys); continue   # ForwardTimelinePlots
        if figure.x == "loadgen_time": draw_availability(output_dir, done, swept_keys); continue      # AvailabilityPlot
        if figure.x == "start_slack": draw_start_slack(output_dir, done, swept_keys); continue        # StartSlackHistogram
        if figure.x == "estimate_error": draw_estimate_error(output_dir, done, swept_keys); continue  # EstimateErrorCdf
        if figure.x == "pick_time": draw_expected_wait(output_dir, done, swept_keys); continue        # ExpectedWaitPlot
        if figure.x == "inflight_time": draw_inflight_queue(output_dir, done, swept_keys); continue   # InflightQueuePlot
        if figure.x == "x_key": draw as below
        else: draw as in ThroughputLatencyPlot; continue
        one subplot per metric of the figure, sharing the x-axis, title = metric name
        in each subplot, one line with markers per series: points (x, metric) for the series' rows,
            sorted by x, skipping empty metric values
        y-axis log scale if the figure says so
        legend with series labels when there is more than one series
        x-axis label = x_key
        save as output_dir/plots/<figure name>.html (create plots/ first), full page width (see FigurePage)
```

| Figure (file name) | x | Subplots (metric) | y scale |
|---|---|---|---|
| `latency_e2e` | `x_key` | `e2e_p50_us`, `e2e_p99_us`, `e2e_p999_us` | log |
| `goodput` | `x_key` | `lg_goodput` | linear |
| `outcomes` | `x_key` | `lg_ok / lg_scheduled`, `lg_rejected / lg_scheduled`, `lg_cancelled / lg_scheduled`, `lg_dropped / lg_scheduled`, `lg_error / lg_scheduled`, `lg_not_sent / lg_scheduled` | linear, 0 to 1 |
| `server_counters` | `x_key` | `srv_cancelled_before_processing`, `srv_cancelled_during_processing`, `srv_completed_before_cancel` | linear |
| `throughput_latency` | `lg_goodput` | `e2e_p50_us`, `e2e_p99_us`, `e2e_p999_us` | log |
| `throughput_latency_normalized` | `lg_goodput / (1 - cx_offered_fraction)` | `e2e_p50_us`, `e2e_p99_us`, `e2e_p999_us` | log |
| `server_counters_normalized` | `x_key` | `srv_cancelled_before_processing / cx_sent`, `srv_cancelled_during_processing / cx_sent`, `srv_completed_before_cancel / cx_sent` | linear, 0 to 1 |
| `queue_length` | `time` (s since server start) | one plot: `queue_len` summed over instances, one line per done point ([QueueLengthPlot](#queuelengthplot)) | linear, from 0 |
| `availability` | `loadgen_time` (s since the load generator's `run_start`) | one plot: Availability per `AVAILABILITY_WINDOW_MS` (1000 ms) window, one line per done point ([AvailabilityPlot](#availabilityplot)) | linear, 0 to 1 |
| `forward_latency`, `ewma_latency` (one figure each per backend when a point has `B > 1`) | `forward_time` (s since the Ingress's `run_start`) | median and p99 per `FORWARD_BIN_MS` bin, one line per done point ([ForwardTimelinePlots](#forwardtimelineplots)) | log |
| `inflight_queue` | `inflight_time` (s since the Ingress's `run_start`) | one plot: attempts in flight at each backend, and requests waiting in the Ingress's queue, per done point ([InflightQueuePlot](#inflightqueueplot)) | linear, from 0 |

A fraction is empty when its denominator (`lg_scheduled` or `cx_sent`) is empty or `0`.

`server_counters_normalized` shows what share of the cancels sent ended each way on the server. The three shares
need not add up to 1: ids still pending or in an inbox at shutdown, and stale ids, are never counted
([../../server/cancel_tracker/design.md#cancelmatching](../../server/cancel_tracker/design.md#cancelmatching)).

| `cx_sent` | Counters (before, during, completed) | Plotted | Check |
|---|---|---|---|
| 1000 | (600, 50, 300) | (0.6, 0.05, 0.3) | 600/1000, 50/1000, 300/1000 |
| 0 or empty (no cancels) | any | (empty, empty, empty) | no denominator |

Worked example: with swept keys `[load_gen.global_rate, server.cancel_mode, load_gen.num_clients]`, the x-axis
is `load_gen.global_rate` and the lines are labelled `server.cancel_mode=ignore, load_gen.num_clients=8`,
`server.cancel_mode=ignore, load_gen.num_clients=32`, and so on, one per combination that appears among the
`done` points.

Every figure is an interactive page (**FigurePage**), `plots/<figure name>.html`:

- **Offline.** A page opens in a browser with no network access. Pages may share one script file that the
  plotter writes into `plots/` next to them; nothing else outside `plots/` is needed.
- **Interactive.** Each line can be hidden or shown from the legend, the axes can be zoomed and panned, and
  hovering over a point shows its x value, its y value and its line's label.
- **Layout.** A figure's subplots sit side by side in one row, each with its title above it, sharing the
  figure's legend. The figure spans the full width of the browser window and follows it when the window is
  resized; the subplots split that width equally. Its height is fixed at `FIGURE_HEIGHT_PX = 600`.
- **Legend below.** The legend is horizontal and placed below the subplots, left-aligned, wrapping onto as many
  rows as it needs. The space below the plots grows to fit it, so it never covers a plot or an axis title.
- **Log scale.** A "log" y-axis is used only when every plotted y value of that subplot is above 0; otherwise the
  subplot stays linear, so an empty or zero-valued line never breaks the page.

## ThroughputLatencyPlot

The **ThroughputLatencyPlot** (`throughput_latency.html`) puts measured goodput, not a swept key, on the x-axis. The
series are the same as in every other figure, so with `sweep_order = [load_gen.global_rate, X]` there is one line
per value of `X`, and each line has one point per offered rate.

```
function draw_throughput_latency(figure, done, x_key, series, position):
    one subplot per metric, title = metric name
    in each subplot, for each series (same order and labels as SweepPlots):
        members = rows of the series where lg_goodput and the metric are both non-empty
        sort members by position[row[x_key]]          # the swept order, NOT by goodput
        one line with markers through (row.lg_goodput, metric(row)) for row in members
    x-axis linear, label "lg_goodput (requests/s)"
    y-axis log scale (same positivity rule as the other figures)
    legend with series labels when there is more than one series
    save as output_dir/plots/throughput_latency.html, full page width (see FigurePage)
```

Points are joined in swept order, so past saturation, where goodput stops growing or falls while offered load
rises, a line bends back on itself instead of being re-sorted into a misleading monotone curve.

Worked example: `sweep_order = ["load_gen.global_rate", "ingress.cancel_rate_fraction"]` with 3 rates and 2
fractions gives 2 lines, labelled `ingress.cancel_rate_fraction=0.01` and `…=0.5`, of 3 points each:

| Line | Points in order (`global_rate` → (goodput, p99)) |
|---|---|
| `…=0.01` | 10 → (9.9, 1100), 100 → (99.0, 1300), 1000 → (950.0, 4000) |
| `…=0.5` | 10 → (5.0, 1050), 100 → (50.1, 1200), 1000 → (480.0, 2500) |

With no swept keys there is one line, `all`, of one point. A done point with an empty `lg_goodput` is left out of
this figure only.

## CancelOfferedFraction

The **CancelOfferedFraction** of a point is the cancel load it offered, relative to its request load: the
Ingress's `cancel_rate` over the load generator's `global_rate`, both read from the point's `params.json`
argument lists. With a CancelRateFraction sweep it equals the swept fraction up to float rounding
([../config/design.md#cancelratefraction](../config/design.md#cancelratefraction)).

```
function cancel_offered_fraction(params):
    if params has ingress_args:
        c = value of cancel_rate in params.ingress_args, or 0 if absent   # the Ingress default: no cancels
    else:                                                              # a run made before the Ingress
        if params.canceller_args is none: return empty                 # canceller disabled
        c = value of cancel_rate in params.canceller_args
    g = value of global_rate in params.loadgen_args
    if c or g is empty, or g == 0: return empty
    return float(c) / float(g)
```

| `global_rate` | `cancel_rate` | `cx_offered_fraction` |
|---|---|---|
| 1000 | 200.0 | 0.2 |
| 500 | 5.0 | 0.01 |
| 1000 | not set (Ingress) | 0.0 |
| 1000 | (old run, canceller disabled) | empty |

## LbImbalance

**LbImbalance** shows how evenly the Ingress's LoadBalancer spread the point's requests over the backends.

```
function lb_imbalance(summary_path):
    backends = read_json(summary_path).backends, or empty if missing
    if len(backends) < 2: return empty
    f = [b.forwarded for b in backends]
    if min(f) == 0: return empty
    return max(f) / min(f)                                             # float; 1.0 is perfectly even
```

| `forwarded` per backend | `lb_imbalance` |
|---|---|
| (15000, 15000) | 1.0 |
| (15300, 14700) | 1.0408… (15300 / 14700) |
| (30000) (one backend) | empty |
| (30000, 0) | empty |

## ThroughputLatencyNormalizedPlot

The **ThroughputLatencyNormalizedPlot** (`throughput_latency_normalized.html`) is the ThroughputLatencyPlot with
each point's goodput scaled by `1 / (1 - cx_offered_fraction)`. It answers what goodput the same points would
show if the share of load the LoadCanceller aims at had not been removed. Everything else (subplots, series, swept-order
joining, y scale, legend) is as in the ThroughputLatencyPlot.

```
function normalized_goodput(row):
    if row.lg_goodput is empty: return empty
    f = row.cx_offered_fraction, or 0 if empty                         # no cancel load
    if f >= 1: return empty                                            # undefined: point left out
    return row.lg_goodput / (1 - f)                                    # float division
```

x-axis label: `lg_goodput / (1 - cx_offered_fraction) (requests/s)`.

| `lg_goodput` | `cx_offered_fraction` | x | Check |
|---|---|---|---|
| 819.0 | 0.2 | 1023.75 | 819 / 0.8 |
| 491.0 | 0.01 | 495.9596… | 491 / 0.99 |
| 992.0 | empty | 992.0 | f = 0 |
| 50.0 | 1.0 | empty | point left out |

## QueueLengthPlot

The **QueueLengthPlot** (`queue_length.html`) shows each done point's WorkQueue backlog over time, from the servers'
QueueLengthLogs ([../../server/api.md#queuelengthlog-output](../../server/api.md#queuelengthlog-output)). Unlike the
other figures it has time on the x-axis and **one line per point**, not per series.

```
function read_queue_log(path):                     # -> list of (t_ms: u64, queue_len: u64)
    if path does not exist: return none
    rows = []
    for each line after the header "t_ms,queue_len":
        if the line is not two decimal integers separated by ",": stop   # e.g. a truncated last line
        rows.append((t_ms, queue_len))
    return rows

function point_queue_series(pdir, params):         # -> list of (x_s: float, y: u64) | none
    I = params.server_instances, or 1 if absent    # runs made before server instances
    logs = [read_queue_log(pdir/server_<k>.queue.csv) for k in 0 ..= I-1]
    logs = [l for l in logs if l is not none]      # in instance order
    if logs is empty: return none
    m = min(len(l) for l in logs)
    if m == 0: return none                         # some log has a header only
    return [ (logs[0][i].t_ms / 1000, sum(l[i].queue_len for l in logs)) for i in 0 ..= m-1 ]

function draw_queue_length(output_dir, done, swept_keys):
    lines = []
    for row in done, in point-id order:
        s = point_queue_series(output_dir/points/point_<row.point>, params.json of the point)
        if s is none: continue
        label = ", ".join(k + "=" + row[k] for k in swept_keys) or ("point " + row.point)
        lines.append((label, s))
    if lines is empty:
        delete output_dir/plots/queue_length.html if it exists; return     # not an error
    one plot; for each (label, s) in lines: a line without markers through s
    x-axis linear, label "time since server start (s)"
    y-axis linear from 0, label "queue_len (waiting jobs, all instances)"
    legend with the labels when there is more than one line
    save as output_dir/plots/queue_length.html, full page width (see FigurePage)
```

- **Instances are summed by row index.** All instances of a point use the same `queue_sample_interval_ms` and start
  within a few milliseconds of each other, so row `i` of every log is the same moment to within one interval.
  Rows beyond the shortest log are dropped, and the x value comes from instance 0's log (the first present one).
- **Time starts at the server's start**, not the load's. The first part of each line is the idle time before the
  Ingress and the load generator start.
- **Labels name the point**, not a series: the values of every swept key, so each line is one SweepPoint.

Worked example, one point with 2 instances:

| `i` | instance 0 (`t_ms`, `queue_len`) | instance 1 (`t_ms`, `queue_len`) | Plotted (x s, y) | Check |
|---|---|---|---|---|
| 0 | (0, 0) | (0, 1) | (0.0, 1) | 0 + 1 |
| 1 | (10, 2) | (10, 0) | (0.01, 2) | 2 + 0 |
| 2 | (20, 5) | (21, 1) | (0.02, 6) | 5 + 1; x from instance 0 |
| 3 | — (3 rows) | (30, 4) | not plotted | beyond the shortest log (m = 3) |

| Situation | Result |
|---|---|
| No QueueLengthLog files for a point (e.g. a run made before them) | Point left out |
| One instance's file missing, the other present | Plotted from the present instance only |
| A log with a header only | Point left out (`m = 0`) |
| Truncated last line | Rows up to it are used |
| No done point has a log | No `queue_length.html`; any earlier one is deleted |

Non-goal: no PointTable column summarizes the queue length in this version.

## ForwardTimelinePlots

The **ForwardTimelinePlots** show what the Ingress's LoadBalancer saw over time, from its ForwardLog
(`ingress.forwards.csv`, [../../ingress/api.md#output_pathforwardscsv](../../ingress/api.md#output_pathforwardscsv)):

- `forward_latency.html`: the latency of `ok` forwards;
- `ewma_latency.html`: the backend's EwmaLatency recorded with every forward.

Each figure has two subplots, the median and the p99 of the values in each time bin of `FORWARD_BIN_MS = 20` ms.
Like the QueueLengthPlot, each figure has **one line per done point**. When some done point has more than one
backend, each backend gets its own pair of figures, `forward_latency_server_<k>.html` and
`ewma_latency_server_<k>.html`, holding only that backend's rows.

```
FORWARD_BIN_MS = 20

function read_forward_log(path):                   # -> list of (t_ns, server_id, outcome, latency_ns, ewma_ns) | none
    if path does not exist: return none
    rows = []
    for each line after the header (its first five columns are "t_ns,server_id,outcome,latency_ns,ewma_latency_ns"):
        parse t_ns, server_id, latency_ns as decimal integers, outcome as a word, ewma_ns as a float,
        from the first five fields; later fields (exec_ns, ewma_exec_ns, ...) are ignored
        if any of those fails to parse or the line has fewer than 5 fields: stop    # e.g. a truncated last line
        rows.append(...)
    return rows

function percentile(values, q):                    # nearest rank, q in {50, 99}; values not empty
    v = sort ascending(values)
    return v[ (q * len(v) + 99) div 100 - 1 ]      # rank = ceil(q * n / 100), exact in integers

function bin_series(rows, value, q):               # -> list of (x_s: float, y_ms: float), bins in increasing order
    bins = group rows by t_ns div (FORWARD_BIN_MS * 1_000_000)
    return [ (b * FORWARD_BIN_MS / 1000, percentile([value(r) for r in bins[b]], q) / 1e6)
             for b in sorted keys of bins ]        # empty bins have no key, so they are skipped

FIGURES_FWD = [ ("forward_latency", rows -> [r for r in rows if r.outcome == ok], r -> r.latency_ns,
                 "ok forward latency (ms)"),
                ("ewma_latency",    rows -> rows,                                  r -> r.ewma_ns,
                 "EwmaLatency (ms)") ]

function draw_forward_timelines(output_dir, done, swept_keys):
    logs = []
    for row in done, in point-id order:
        pdir = output_dir/points/point_<row.point>
        rows = read_forward_log(pdir/ingress.forwards.csv)
        if rows is none: continue
        B = len(backends) of pdir/ingress.summary.json if it exists, else 1 + max server_id in rows, else 1
        label = ", ".join(k + "=" + row[k] for k in swept_keys) or ("point " + row.point)
        logs.append((label, B, rows))
    produced = []
    B_max = max(B over logs), or 0 if logs is empty
    for (name, select, value, ylabel) in FIGURES_FWD:
        targets = [(name, none)] if B_max == 1 else [(name + "_server_" + k, k) for k in 0 ..= B_max-1]
        for (file, k) in targets:
            lines = []
            for (label, B, rows) in logs:
                r = select(rows if k is none else [x for x in rows if x.server_id == k])
                if r is empty: continue
                lines.append((label, bin_series(r, value, 50), bin_series(r, value, 99)))
            if lines is empty: continue
            two subplots side by side, titles "median per 20 ms" and "p99 per 20 ms"
            in each, one line with small markers per (label, series), through its points in x order
            x-axis linear, label "time since first /ping at the Ingress (s)"
            y-axis log, label ylabel
            legend with the labels when there is more than one line
            if name == "forward_latency": overlay gc_events(pdir, [k or 0], origin(pdir, "ingress.summary.json"),
                                                         t_end_s) on both subplots ([GcOverlay](#gcoverlay))
            save as output_dir/plots/<file>.html, full page width (see FigurePage)
            produced.append(file)
    delete every output_dir/plots/forward_latency*.html and ewma_latency*.html not in produced   # stale ones
```

- **Time base.** `t_ns` is measured from the Ingress's `run_start`, its first `/ping`, so every point starts at 0
  with its traffic.
- **Only `ok` latencies.** Rejected, reset and failed forwards end early or late for reasons other than the
  backend's speed, as in the load generator's latency statistics. The EwmaLatency figure uses every row, because
  each one records the value the LoadBalancer held at that moment.
- **Labels name the point**, as in the QueueLengthPlot.
- **Bins are left-closed**: a row at exactly `20 ms` is in the second bin.

Worked example, one point, one backend, `ewma_beta = 0.7`:

| `t_ns` | outcome | `latency_ns` | `ewma_latency_ns` | Bin (`t_ns div 20_000_000`) |
|---|---|---|---|---|
| 1_000_000 | ok | 2_000_000 | 1_300_000 | 0 |
| 5_000_000 | ok | 4_000_000 | 2_110_000 | 0 |
| 19_999_999 | rejected | 1_000_000 | 2_110_000 | 0 |
| 20_000_000 | ok | 3_000_000 | 2_377_000 | 1 |
| 65_000_000 | ok | 10_000_000 | 4_663_900 | 3 |

| Figure | Bin (x s) | Values | median (rank) | p99 (rank) |
|---|---|---|---|---|
| `forward_latency` | 0 (0.0) | ok: 2, 4 ms | 2 ms (`(50×2+99) div 100 = 1`) | 4 ms (`(99×2+99) div 100 = 2`) |
| `forward_latency` | 1 (0.02) | 3 ms | 3 ms | 3 ms |
| `forward_latency` | 3 (0.06) | 10 ms | 10 ms | 10 ms |
| `ewma_latency` | 0 (0.0) | 1.3, 2.11, 2.11 ms | 2.11 ms (`(150+99) div 100 = 2`) | 2.11 ms (`(297+99) div 100 = 3`) |
| `ewma_latency` | 1 (0.02) | 2.377 ms | 2.377 ms | 2.377 ms |
| `ewma_latency` | 3 (0.06) | 4.6639 ms | 4.6639 ms | 4.6639 ms |

Bin 2 has no row, so the lines go straight from x = 0.02 to x = 0.06.

| Situation | Result |
|---|---|
| No `ingress.forwards.csv` for a point (e.g. a run made before the ForwardLog) | Point left out |
| A file with a header only, or no `ok` row for the latency figure | Point left out of that figure |
| Truncated last line | Rows up to it are used |
| Every done point has `B = 1` | `forward_latency.html` and `ewma_latency.html` |
| Some done point has `B = 2` | `forward_latency_server_0.html`, `…_server_1.html`, and the same for `ewma_latency`; a point with `B = 1` appears only in the `_server_0` figures |
| No done point has a ForwardLog | No forward timeline figure; earlier ones are deleted |

## AvailabilityPlot

The **AvailabilityPlot** (`availability.html`) shows, for each done point, the share of the client's requests that
finished in time, over time, from the load generator's Requests CSV
([../../load_generator/metrics/api.md#requests-csv](../../load_generator/metrics/api.md#requests-csv)).

**Availability** at time `t` is the number of requests that finished under the SLO divided by the number of
requests that finished, among the requests **sent** in the `AVAILABILITY_WINDOW_MS = 1000` ms window centred on `t`
(their `send_ns`, the first copy's send, lies in it):

- **Finished:** the row has an `end_ns` (`ok`, `rejected`, `cancelled`, `dropped`, `error`); `not_sent` rows are
  ignored. A row is one logical request however many RequestCopies it sent, so retries are never counted twice.
- **StallWindowRequests are skipped:** a row with `in_stall_window = 1` is neither finished nor under the SLO
  ([../../load_generator/client/design.md#stallwindow](../../load_generator/client/design.md#stallwindow)). A CSV
  without that column (made before the StallWindow existed) has no such rows. Windows that hold only skipped rows
  are empty and are not drawn.
- **Under the SLO:** `outcome == ok` and `end_ns - send_ns <= slo_ms × 1_000_000`, the clock the client's SLO
  cancellation uses (`send_ns` is the first copy's send). A cancelled, dropped, rejected or failed request is
  finished but never under the SLO.

```
function read_requests(path):                      # -> list of (end_ns, send_ns, ok) | none
    if path does not exist: return none
    rows = []
    for each line after the header:
        split into the Requests CSV columns; stop at a line without all of them (e.g. a truncated last line)
        if end_ns is empty: continue                # not_sent
        if the in_stall_window column exists and is "1": continue   # StallWindowRequest
        rows.append((end_ns, send_ns, outcome == "ok"))
    return rows

AVAILABILITY_WINDOW_MS = 1000

function availability_series(rows, slo_ns):        # -> list of (x_s, availability), windows in increasing order
    W = AVAILABILITY_WINDOW_MS * 1_000_000          # 1 s
    windows = group rows by send_ns div W           # window b is [b W, (b+1) W), centred on (b + 1/2) W
    return [ ((b + 0.5) * AVAILABILITY_WINDOW_MS / 1000,
              count of r in windows[b] with r.ok and r.end_ns - r.send_ns <= slo_ns) / len(windows[b]))
             for b in sorted keys of windows ]      # empty windows have no key, so they are skipped

function draw_availability(output_dir, done, swept_keys):
    lines = []
    for row in done, in point-id order:
        pdir = output_dir/points/point_<row.point>
        rows = read_requests(pdir/loadgen.requests.csv)
        slo_ms = value of slo_ms in loadgen_args of pdir/params.json
        if rows is none or rows is empty or slo_ms is none: continue
        s = availability_series(rows, round(slo_ms * 1_000_000))
        t_end_s = s[last].x + AVAILABILITY_WINDOW_MS / 2000
        gc = gc_events(pdir, [0 ..= I-1], origin(pdir, "loadgen.summary.json"), t_end_s)   # GcOverlay
        bound = capacity_bound(pdir, t_end_s)                         # CapacityBound, or none
        lines.append((label as in the QueueLengthPlot, s, gc, bound, the point's color index))
    if lines is empty: delete output_dir/plots/availability.html if it exists; return
    one plot; for each line: a line with small markers through s, in the point's color, and, if its bound is not
    none, a dashed step line (horizontal, then vertical) through the bound in the same color, named
    "<label> capacity bound"
    overlay each line's gc as in [GcOverlay](#gcoverlay), from y 0 to 1
    x-axis linear, label "time since the load generator's run start (s)"; y-axis linear 0 to 1, label "availability"
    legend with the labels when there is more than one line
    save as output_dir/plots/availability.html, full page width (see FigurePage)
```

- **Grouped by send time.** A request counts in the window it was sent in, whenever it finished. A request stuck on a
  frozen server, or answered late, therefore shows as a failure at the moment it was sent, not when it was finally
  answered or abandoned (which can be the DrainDeadline, long after the run). Requests that finish after the run
  still count, so the last windows are complete only once the client's drain has ended.
- **Window and x.** The window centred on `t` is `[t - 500 ms, t + 500 ms)`. Evaluating it at the centres
  `t = 0.5, 1.5, 2.5, … s` gives disjoint windows. One second holds enough requests for a stable ratio even at the
  tens of req/s of the CPU-burn runs (40 to 60 per window at 40 to 60 req/s), where 200 ms windows held only 8 to
  12 and the line jumped in steps of about 10%. Effects of a few seconds (a WorkerFreeze, a retry wave) still span
  several windows; shorter ones, such as single GC cycles, are smoothed.
- **Integer test.** `slo_ns = round(slo_ms × 1_000_000)` once per point; the per-row comparison is in integers.
- **Color.** The color index is the point's position among the done points with a Requests CSV, as in the
  ForwardTimelinePlots.

Worked example, `slo_ms = 50` (`slo_ns = 50_000_000`):

| `end_ns` | `send_ns` | outcome | Window (`send_ns div 1_000_000_000`) | Under SLO | Why |
|---|---|---|---|---|---|
| 10_000_000 | 0 | ok | 0 | yes | 10 ms |
| 480_000_000 | 400_000_000 | ok | 0 | no | 80 ms > 50 ms |
| 999_999_999 | 900_000_000 | cancelled | 0 | no | not ok |
| 1_000_000_000 | 960_000_000 | ok | 0 | yes | 40 ms; sent in window 0, though it ends in window 1 |
| 1_500_000_000 | 1_450_000_000 | ok | 1 | yes | exactly 50 ms: `<=` |
| (empty) | (empty) | not_sent | — | — | not finished |
| 3_700_000_000 | 3_660_000_000 | rejected | 3 | no | not ok |

| Window | x (s) | Availability | Check |
|---|---|---|---|
| 0 | 0.5 | 2/4 | two of four |
| 1 | 1.5 | 1 | one of one |
| 2 | — | skipped | no row ends in it |
| 3 | 3.5 | 0 | zero of one |

| Situation | Result |
|---|---|
| No `loadgen.requests.csv`, or no finished row | Point left out |
| No `loadgen.summary.json` `run_start_unix_ns` (a run made before it) | Line drawn, no GC overlay |
| No `server_<k>.gc.csv` for any instance | Line drawn, no GC overlay |
| No done point drawable | No `availability.html`; an earlier one is deleted |

## CapacityBound

The **CapacityBound** of a point is the highest availability it could sustain in steady state at each moment: the
servers' combined capacity divided by the offered rate, capped at 1. When capacity falls below the offered rate, at
most that fraction of the requests can be served, whatever the Ingress does; the rest must miss the SLO. It is drawn
dashed in the [AvailabilityPlot](#availabilityplot).

```
function capacity_bound(pdir, t_end_s):           # -> list of (x_s, bound), a step function | none
    params = pdir/params.json; S = dict(params.server_args); G = dict(params.loadgen_args)
    if S.workload not in {sleep, sleep_constant}: return none      # CPU-bound workloads: cores, not workers, limit
    Wk = S.n_worker_threads; I = params.server_instances
    origin = run_start_unix_ns of pdir/loadgen.summary.json        # the time base of the AvailabilityPlot
    for k in 0 ..= I-1:                                            # cap[k]: steps (x_s, req/s)
        sc = the entry of params.scenarios whose service_scenario has "stream" == k
        if sc exists and pdir/server_<k>.scenario.csv exists:      # ScenarioAssignment
            rate(state) = 0 if state.stall else Wk * 1e6 / state.service_us
            cap[k] = [ ((unix_ns - origin) / 1e9, rate(state)) for each row of server_<k>.scenario.csv ]
        else if S.response_rate is set:
            base = Wk * S.response_rate                            # 1 / response_rate s per request and worker
            if params.freeze is not none and params.freeze.instance == k:
                cap[k] = [(0, base), (params.freeze.freeze_after_ms / 1000, 0)]   # WorkerFreeze, see below
            else: cap[k] = [(0, base)]
        else: return none
    offered = steps of G.rate_schedule as (start_s, rate) if set, else [(0, G.global_rate)]   # RateSchedule
    xs = sorted set of every step time of cap[*] and offered, clamped to [0, t_end_s], plus 0
    return [ (x, min(1, sum(value of cap[k] at x) / (value of offered at x))) for x in xs ]
                                                   # value at x: the last step at or before x (before the first: first)
```

- **Steady state.** It ignores backlog and slack: right after capacity drops, requests already queued within their
  SLO can still finish, so availability may sit above the bound for up to about an SLO; and capacity spent on
  duplicate work (hedges) or lost to a stuck window is not subtracted, so real availability can sit below it.
- **Time base.** ScenarioClock rows carry `unix_ns`, converted with the load generator's run start like the
  GcOverlay. A WorkerFreeze has no recorded time: it starts `freeze_after_ms` after the frozen server's first
  admitted `/ping`, taken here as the load generator's run start (the first request arrives within milliseconds).
- **Not drawn** for `cpu_burn` and `message_buffer` (their capacity depends on cores), or when a needed value is
  missing (no `response_rate` and no scenario).

Worked example, `n_worker_threads = 40`:

| Servers | Offered | Capacity | Bound | Check |
|---|---|---|---|---|
| both fast (400 ms) | 120 | 100 + 100 | 1 | min(1, 200 / 120) |
| one down, one fast | 120 | 0 + 100 | 0.8333 | 100 / 120 |
| one crawl (1.6 s), one fast | 120 | 25 + 100 | 1 | 125 >= 120 |
| near (1.25 s) + slow (800 ms) | 120 | 32 + 50 | 0.6833 | 82 / 120 |
| both fast, RateSchedule step 200 | 200 | 100 + 100 | 1 | 200 / 200 |
| one frozen (freeze run) | 120 | 0 + 2.5 × 40 | 0.8333 | `response_rate = 2.5` |

## StartSlackHistogram

The **StartSlackHistogram** (`start_slack.html`) shows, for each done point, how the requests' StartSlack is
distributed: how much time was left before the RequestDeadline when a worker picked the request up
([../../protocol/design.md#execreport](../../protocol/design.md#execreport)). It reads the `start_slack_ns` column of
the load generator's Requests CSV
([../../load_generator/metrics/api.md#requests-csv](../../load_generator/metrics/api.md#requests-csv)).

- **Samples:** every row whose `start_slack_ns` is not empty (`ok` and `rejected` answers from a server that sent an
  ExecReport, with a RequestDeadline). Rows with `in_stall_window = 1` are skipped, as in the AvailabilityPlot.
- **Bins:** `START_SLACK_BIN_MS = 100` ms wide, by floor division, so bin `b` is `[b W, (b+1) W)` and negative
  slacks fall in negative bins. Every bin from the point's smallest to its largest non-empty bin is drawn, empty
  ones at 0, so the line shows gaps instead of bridging them.
- **y** is the fraction of the point's samples in the bin, so points with different rates compare directly.
- **Before and after the failure.** A point with a WorkerFreeze has a **FailureTime**: its `freeze_after_ms`, taken
  from `params.json` `freeze` (the FreezeTarget,
  [../config/design.md#freezetarget](../config/design.md#freezetarget)) or else from a `freeze_after_ms` in
  `server_args`. The page then has three subplots side by side: all samples, the samples of requests first sent
  before the FailureTime (`send_ns < freeze_after_ms × 1_000_000`), and those sent at or after it. Each subplot's
  fractions are of its own samples. A point without a FailureTime appears only in the first subplot, and a run where
  no drawn point has one keeps the single plot.
- **Clock of the split.** `send_ns` is on the load generator's run clock, while the freeze is armed by the frozen
  server's first queued `/ping`, a few milliseconds after the load generator's first send. The split is therefore
  approximate by those few milliseconds, which is far below the 100 ms bins.

```
START_SLACK_BIN_MS = 100

function read_start_slacks(path):                 # -> list of (send_ns, start_slack_ns) | none
    if path does not exist: return none
    header = first line
    if "start_slack_ns" not in header: return []   # a run made before the ExecReport
    slacks = []
    for each later line:
        split into the header's columns; stop at a line without all of them (e.g. a truncated last line)
        if the in_stall_window column exists and is "1": continue    # StallWindowRequest
        if start_slack_ns is empty: continue
        slacks.append((integer send_ns, signed decimal integer of start_slack_ns))   # stop at a line where either does not parse
    return slacks

function start_slack_histogram(slacks):            # slacks: list of i64, not empty; -> list of (x_s, fraction), bins in order
    W = START_SLACK_BIN_MS * 1_000_000
    counts = count of slacks per s div W           # floor division: -1 div W = -1
    lo = smallest key of counts; hi = largest key of counts
    return [ ((b + 0.5) * START_SLACK_BIN_MS / 1000, counts.get(b, 0) / len(slacks)) for b in lo ..= hi ]

function failure_time_ms(params):                  # -> integer ms | none (FailureTime)
    if params.freeze is set: return params.freeze.freeze_after_ms
    if server_args has freeze_after_ms: return that value
    return none

function split_histograms(samples, failure_ms):    # -> (all, before, after); before/after none when not split
    all = start_slack_histogram([s for (_, s) in samples])
    if failure_ms is none: return (all, none, none)
    F = failure_ms * 1_000_000
    before = [s for (t, s) in samples if t < F];  after = [s for (t, s) in samples if t >= F]
    return (all, start_slack_histogram(before) if before not empty else none,
                 start_slack_histogram(after)  if after  not empty else none)

function draw_start_slack(output_dir, done, swept_keys):
    lines = []
    for row in done, in point-id order:
        pdir = output_dir/points/point_<row.point>
        samples = read_start_slacks(pdir/loadgen.requests.csv)
        if samples is none or samples is empty: continue
        hists = split_histograms(samples, failure_time_ms(pdir/params.json))
        lines.append((label as in the QueueLengthPlot, hists, the point's color index))
    if lines is empty: delete output_dir/plots/start_slack.html if it exists; return
    split = some line has a before or an after histogram
    subplots: ["all requests"] + (["sent before the failure", "sent after the failure"] if split)
    in each subplot, for each line with a histogram for it: a line with small markers, in the point's color,
        in the point's legend group (one legend entry; hiding the point hides it in every subplot)
    in each subplot, a dashed vertical line at x = 0 (the RequestDeadline: left of it the request was already late)
    x-axis linear, label "start slack: RequestDeadline - worker pick-up (s)"; y-axis linear from 0,
        label "fraction of requests"
    legend with the labels when there is more than one line
    save as output_dir/plots/start_slack.html, full page width (see FigurePage)
```

- **Color.** The color index is the point's position among the drawn points, as in the AvailabilityPlot.
- **Clocks.** The StartSlack mixes the client's and the server's wall clocks, so the histogram is shifted by their
  offset; the plot does not correct for it.

Worked example, `W = 100_000_000` ns, six samples:

| `start_slack_ns` | Bin (`div W`, floor) | Why |
|---|---|---|
| 5_000_000_000 | 50 | exactly on a bin edge: the upper bin |
| 4_999_999_999 | 49 | |
| 4_950_000_000 | 49 | |
| -1 | -1 | 1 ns late: floor, not toward zero |
| -100_000_000 | -1 | |
| -100_000_001 | -2 | |

| Bin | x (s) | Fraction | Check |
|---|---|---|---|
| -2 | -0.15 | 1/6 | (-2 + 0.5) × 0.1 |
| -1 | -0.05 | 2/6 | |
| 0 ..= 48 | 0.05 ..= 4.85 | 0 | empty bins between `lo` and `hi` are drawn at 0 |
| 49 | 4.95 | 2/6 | |
| 50 | 5.05 | 1/6 | |

| Situation | Result |
|---|---|
| No `loadgen.requests.csv`, no `start_slack_ns` column, or no sample | Point left out |
| No done point drawable | No `start_slack.html`; an earlier one is deleted |
| No drawn point has a FailureTime | One subplot (all requests), as before |
| A point with a FailureTime but no sample on one side | Its line is missing from that subplot only |

Split worked example, `freeze_after_ms = 60000` (`F = 60_000_000_000`):

| `send_ns` | `start_slack_ns` | Subplot | Why |
|---|---|---|---|
| 59_999_999_999 | 4_950_000_000 | before | `< F` |
| 60_000_000_000 | -1_440_000_000 | after | exactly `F`: after |
| 61_000_000_000 | -2_000_000_000 | after | |

Before: one sample, bin 49, fraction 1. After: bins -20 (`-2_000_000_000 div W`) and -15 (`-1_440_000_000 div W`),
fraction 1/2 each, with bins -19 ..= -16 at 0. All: the three samples together.

## EstimateErrorCdf

The **EstimateErrorCdf** (`estimate_error.html`) shows, for each done point, the cumulative distribution of how far
the LoadBalancer's EstimatedFinish `(queue_at_send + 1) × EwmaExecTime / k` was from the time the forward really
took. It reads the Ingress's `forwards.csv` ([../../ingress/api.md#output_pathforwardscsv](../../ingress/api.md#output_pathforwardscsv)),
whose `estimate_ns` column is the EstimatedFinish
([../../ingress/load_balancer/design.md#estimatedfinish](../../ingress/load_balancer/design.md#estimatedfinish)).

- **Samples:** every row with `outcome == ok`, a non-empty `estimate_ns` and `latency_ns > 0`. Its **EstimateError**
  is `err = (latency_ns − estimate_ns) / latency_ns` (binary64): `0` is exact, `0.75` means the estimate was a quarter
  of the real time, `−1` that it was twice the real time. `err <= 1` always; there is no lower bound. Other outcomes
  (a `503`, a reset or failed forward) have no comparable latency and are skipped.
- **CDF:** the samples sorted ascending; the `i`-th (1-based) of `n` is drawn at `(err_i, i / n)`, as a step line
  (horizontal, then vertical), so `y` at `x` is the fraction of the subplot's samples with `err <= x`. Every sample is
  drawn (no binning), over the full range of the data; equal values give a vertical run of steps.
- **Before and after the failure:** split by the forward's pick time `t_ns − latency_ns` against the FailureTime
  (`failure_time_ms`, as in the [StartSlackHistogram](#startslackhistogram)): all, picked before, picked at or after.
  `t_ns` is on the Ingress's run clock, which starts at the first `/ping`, so the split is approximate by the gap
  between that and the freeze's arming, a few milliseconds.

```
function read_estimate_errors(path):               # -> list of (pick_ns, err) | none
    if path does not exist: return none
    header = first line
    if "estimate_ns" not in header: return []      # a run made before the EstimatedFinish
    out = []
    for each later line:
        split into the header's columns; stop at a line without all of them
        if outcome != "ok" or estimate_ns is empty: continue
        lat = integer latency_ns; if lat <= 0: continue
        est = binary64 of estimate_ns
        out.append((integer t_ns - lat, (float(lat) - est) / float(lat)))
    return out

function estimate_error_cdf(errs):                 # errs: list of binary64, not empty; -> list of (x, fraction)
    v = errs sorted ascending
    return [ (v[i - 1], i / len(v)) for i in 1 ..= len(v) ]

function draw_estimate_error(output_dir, done, swept_keys):
    as draw_start_slack, with read_estimate_errors(pdir/ingress.forwards.csv) as the samples (pick_ns as the time of
    the split), estimate_error_cdf in place of the histogram, and:
    lines drawn as steps (horizontal then vertical), without markers
    subplot titles "all ok forwards", "picked before the failure", "picked after the failure"
    a dashed vertical line at x = 0 (exact estimate) in each subplot
    x-axis linear, label "(latency − (queue + 1) × EwmaExecTime / k) / latency"; y-axis linear 0 to 1,
        label "fraction of ok forwards with err <= x"
    save as output_dir/plots/estimate_error.html (deleted if no point has samples)
```

Worked example, one point, FailureTime 1 s (`F = 1_000_000_000` ns), latency 400 ms for every row:

| `t_ns` | outcome | `estimate_ns` | pick_ns | err | Subplot |
|---|---|---|---|---|---|
| 500_000_000 | ok | 400000000 | 100_000_000 | 0 | before |
| 600_000_000 | ok | 800000000 | 200_000_000 | −1 | before |
| 1_500_000_000 | ok | 100000000 | 1_100_000_000 | 0.75 | after |
| 1_600_000_000 | ok | 420000000 | 1_200_000_000 | −0.05 | after |
| 1_700_000_000 | ok | (empty) | — | — | skipped: no estimate |
| 1_800_000_000 | rejected | 400000000 | — | — | skipped: not ok |

| Subplot | Points `(err, fraction)` | Check |
|---|---|---|
| all | (−1, 0.25), (−0.05, 0.5), (0, 0.75), (0.75, 1) | 4 samples, sorted |
| before | (−1, 0.5), (0, 1) | 2 samples |
| after | (−0.05, 0.5), (0.75, 1) | 2 samples |
| a point with errs [0.2, 0.2, 0.5] | (0.2, 1/3), (0.2, 2/3), (0.5, 1) | equal values: a vertical run |

| Situation | Result |
|---|---|
| `forwards.csv` missing, or without an `estimate_ns` column (a run made before it) | Point left out |
| No ok forward with an estimate | Point left out |
| No point drawable | No `estimate_error.html`; an earlier one is deleted |

## InflightQueuePlot

The **InflightQueuePlot** (`inflight_queue.html`) shows, for each done point, how many of the Ingress's attempts
were in flight at each backend and how many requests waited in the Ingress's own queue, over time. Both are exact
step functions rebuilt from per-event logs, on the Ingress's time base (`t_ns` since its `run_start`).

- **In flight at backend `k`** comes from the ForwardLog (`ingress.forwards.csv`, read by `read_forward_log`): every
  row, whatever its outcome, is one attempt at `server_id` that started at `t_ns − latency_ns` and ended at `t_ns`.
- **Waiting in the Ingress queue** comes from the wait-queue trace `ingress.peak_ewma_queue.csv` (header
  `t_ns,worker,event,wait_ns,...`), which only Ingresses with a PeakEwmaDeadline wait queue write; the Experiment Executor fetches it with the
  other Ingress outputs ([../experiment_executor/design.md#point-outputs](../experiment_executor/design.md#point-outputs)). Absent: no waiting line.

```
QUEUE_ENTER = {queued, retry_waiting}
QUEUE_LEAVE = {sent, retry_sent, dropped, gone, retry_gone}

function read_wait_events(path):                   # -> list of (t_ns, +1 | -1) | none
    if path does not exist: return none
    out = []
    for each line after the header:
        t_ns, worker, event, wait_ns = its first four columns; stop at a line where t_ns or wait_ns is not a
            decimal integer (e.g. a truncated last line)
        if event in QUEUE_ENTER: out.append((t_ns, +1))
        else if event in QUEUE_LEAVE and not (event == dropped and wait_ns == 0): out.append((t_ns, -1))
        # a "dropped" with wait_ns 0 never waited (dropped at admission); other events are ignored
    return out

function step_series(events):                      # [(t_ns, delta)] -> [(x_s, y)]
    y = 0; out = [(0.0, 0)]
    for (t, group) in events grouped by t_ns, in increasing t_ns:     # all deltas at one instant at once
        y = max(0, y + sum of the group's deltas)                     # a leave whose enter was lost: clamp
        out.append((t / 1e9, y))
    return out

function point_inflight_series(pdir):              # -> list of (name, [(x_s, y)]) | none
    F = read_forward_log(pdir/ingress.forwards.csv); W = read_wait_events(pdir/ingress.peak_ewma_queue.csv)
    if F is none and W is none: return none
    lines = []
    for k in the distinct server_id of F, ascending:
        ev = [(t - latency, +1), (t, -1) for each row (t, k, _, latency, _) of F], with t - latency floored at 0
        lines.append(("in flight at server " + k, step_series(ev)))
    if W is not none: lines.append(("waiting in Ingress queue", step_series(W)))
    return lines

function draw_inflight_queue(output_dir, done, swept_keys):
    lines = []
    for row in done, in point-id order:
        L = point_inflight_series(output_dir/points/point_<row.point>)
        if L is none: continue
        label = ", ".join(k + "=" + row[k] for k in swept_keys) or ("point " + row.point)
        for (name, s) in L: lines.append((label + ": " + name, s))
    if lines is empty:
        delete output_dir/plots/inflight_queue.html if it exists; return     # not an error
    one plot; for each (label, s) in lines: a line without markers, drawn as steps (horizontal, then vertical)
    x-axis linear, label "time since Ingress start (s)"
    y-axis linear from 0, label "requests"
    legend with the labels
    save as output_dir/plots/inflight_queue.html, full page width (see FigurePage)
```

- **Exact, not sampled.** Each event moves the line at its own instant; nothing is binned.
- **Retries count.** An LbRetry is one more attempt in flight, and one more entry while it waits.
- **What it does not show.** Work a backend still holds after the Ingress ended the attempt (a cancelled attempt
  before the server's next check) is not in flight here.

Worked example (one point, two backends):

| Input | Events | Plotted | Check |
|---|---|---|---|
| ForwardLog `(1.0 s, 0, ok, 0.4 s)`, `(1.2 s, 0, ok, 0.5 s)` | server 0: +1 at 0.6, +1 at 0.7, −1 at 1.0, −1 at 1.2 | (0,0), (0.6,1), (0.7,2), (1.0,1), (1.2,0) | starts `t − latency` |
| ForwardLog `(2.0 s, 1, cancelled, 0.1 s)` | server 1: +1 at 1.9, −1 at 2.0 | (0,0), (1.9,1), (2.0,0) | every outcome counts |
| queue: `queued` 0.1 s, `queued` 0.1 s, `sent` 0.3 s, `dropped` (wait 0) 0.4 s, `dropped` (wait 0.5 s) 0.6 s | +2 at 0.1, −1 at 0.3, −1 at 0.6 | (0,0), (0.1,2), (0.3,1), (0.6,0) | same instant grouped; admission drop ignored |

| Situation | Result |
|---|---|
| Neither file for a point (e.g. a run made before them) | Point left out |
| No queue trace (Go Ingress, or a filter without a wait queue) | Only the in-flight lines |
| Truncated last line | Rows up to it are used |
| No done point has either file | No `inflight_queue.html`; any earlier one is deleted |

## ExpectedWaitPlot

The **ExpectedWaitPlot** (`expected_wait.html`) shows, over time, the quantity `(outstanding + 1) × EwmaExecTime`
that the LoadBalancer sees for each backend at every pick: the mean-based time to completion a request placed on that
backend would face. It reads the Ingress's PickLog, `ingress.picks.csv`
([../../ingress/api.md#output_pathpickscsv](../../ingress/api.md#output_pathpickscsv)). One subplot per backend,
side by side on one page, with one line per done point.

- **Samples:** every PickLog row with a non-empty `ewma_exec_ns` (a backend without an ExecutionTime sample yet has
  no value). The value is `(outstanding + 1) × ewma_exec_ns / 1e9` seconds, in binary64.
- **Bins:** `EXPECTED_WAIT_BIN_MS = 200` ms windows of `t_ns` (floor division); each window's y is the **mean** of
  its samples for that backend, at the window centre. Windows without samples are not drawn. A backend that the
  LiveSet or the DeadlineFilter excludes keeps getting rows (every pick records every backend), so its line goes on.
- **Reference:** a dashed horizontal line at the SLO (`slo_ms / 1000` s from each drawn point's `loadgen_args`,
  one line per distinct value) in every subplot: a request starts with that much time left.

```
EXPECTED_WAIT_BIN_MS = 200

function read_pick_log(path):                      # -> list of (t_ns, server_id, outstanding, ewma_ns | none) | none
    if path does not exist: return none
    header = first line; it must start with "t_ns,server_id,outstanding,ewma_exec_ns", else return []
    rows = []
    for each later line:
        split on ","; stop at a line with fewer than 4 fields or whose first three fields are not integers
            (outstanding may be negative) or whose ewma_exec_ns is neither empty nor a float   # e.g. truncated
        rows.append((t_ns, server_id, outstanding, float(ewma_exec_ns) if not empty else none))
    return rows

function expected_wait_series(rows, s):            # -> list of (x_s, mean_s), windows in increasing order
    W = EXPECTED_WAIT_BIN_MS * 1_000_000
    v = group [ (outstanding + 1) * ewma_ns / 1e9 for (t, id, outstanding, ewma_ns) in rows
                if id == s and ewma_ns is not none ] by t div W
    return [ ((b + 0.5) * EXPECTED_WAIT_BIN_MS / 1000, sum(v[b]) / len(v[b])) for b in sorted keys of v ]

function draw_expected_wait(output_dir, done, swept_keys):
    lines = []                                     # (label, {server_id: series}, color index)
    for row in done, in point-id order:
        rows = read_pick_log(output_dir/points/point_<row.point>/ingress.picks.csv)
        if rows is none or rows is empty: continue
        per_server = { s: expected_wait_series(rows, s) for s in the distinct server_ids of rows, ascending }
        per_server = { s: series for (s, series) in per_server if series is not empty }
        if per_server is empty: continue
        lines.append((label as in the QueueLengthPlot, per_server, the point's color index))
    if lines is empty: delete output_dir/plots/expected_wait.html if it exists; return
    servers = sorted union of the server ids over lines
    subplots: one per server, titled "server <id>", in that order
    in subplot s, for each line with a series for s: a line with small markers, in the point's color and legend
        group (one legend entry per point, shown in its first subplot)
    in every subplot, a dashed horizontal line at each distinct slo_ms / 1000 of the drawn points
    x-axis linear, label "time since the Ingress's run start (s)"; y-axis linear from 0,
        label "(outstanding + 1) × EwmaExecTime (s)"
    save as output_dir/plots/expected_wait.html, full page width (see FigurePage)
```

- **Mean, not max.** The window mean follows the queue's level; single-pick spikes of one window are averaged out.
- **Not the filter's decision.** The current DeadlineFilter tests an M/M/k on-time probability, which also uses the
  WorkerCount; this plot shows the plain mean-based quantity. The PickLog keeps
  `worker_count`, so other derived curves can be drawn from the same file.

Worked example, `W = 200_000_000` ns:

| `t_ns` | `server_id` | `outstanding` | `ewma_exec_ns` | Value (s) | Window |
|---|---|---|---|---|---|
| 100_000_000 | 0 | 12 | 140_000_000 | 1.82 | 0 |
| 150_000_000 | 0 | 2 | 140_000_000 | 0.42 | 0 |
| 150_000_000 | 1 | 0 | (empty) | — | skipped |
| 250_000_000 | 0 | 0 | 100_000_000 | 0.1 | 1 |

Server 0: window 0 at x = 0.1 s, y = (1.82 + 0.42) / 2 = 1.12; window 1 at x = 0.3 s, y = 0.1. Server 1 has no
sample, so it gets no line (and no subplot if no point has one).

| Situation | Result |
|---|---|
| No `ingress.picks.csv` (a run from before the PickLog), or no row with an EwmaExecTime | Point left out |
| No done point drawable | No `expected_wait.html`; an earlier one is deleted |

## GcOverlay

When a point has the servers' GcEvents (`server_<k>.gc.csv`, written with `[server] gc_trace`,
[../experiment_executor/design.md#gcevents](../experiment_executor/design.md#gcevents)), the `forward_latency`
figures and the [AvailabilityPlot](#availabilityplot) show each garbage-collection cycle as a vertical line at the
cycle's start, on the figure's own time axis. Each figure gives the instances whose cycles it shows and the
wall-clock origin of its time axis:

| Figure | Instances | Origin (`origin_unix_ns`) |
|---|---|---|
| `forward_latency` (every point has `B = 1`) | 0 | `run_start_unix_ns` of `ingress.summary.json` |
| `forward_latency_server_<k>` | `k` | `run_start_unix_ns` of `ingress.summary.json` |
| `availability` | `0 ..= I-1`, all of the point's instances together | `run_start_unix_ns` of `loadgen.summary.json` |

```
function read_gc_log(path):                        # -> list of (t_unix_ns, cycle, stw_start_ms, mark_ms, stw_end_ms) | none
    if path does not exist: return none
    rows = []
    for each line after the header "t_unix_ns,cycle,stw_start_ms,mark_ms,stw_end_ms":
        if the line does not have 5 fields, the first two decimal integers and the last three decimal numbers: stop
        rows.append(...)
    return rows

function origin(pdir, summary_file):               # -> u64 | none
    return run_start_unix_ns of pdir/<summary_file>, or none if the file or the key is missing, or it is 0

function gc_events(pdir, instances, start, t_end_s):  # -> list of (x_s, cycle, stw_start_ms, mark_ms, stw_end_ms) | none
    logs = [read_gc_log(pdir/server_<k>.gc.csv) for k in instances]
    logs = [l for l in logs if l is not none]
    if logs is empty or start is none: return none
    events = []
    for (t, c, a, m, b) in every row of logs, in instance order then file order:
        x = (t - start) / 1e9                       # integer difference first, then one division
        if 0 <= x <= t_end_s: events.append((x, c, a, m, b))
    return events sorted by x (stable)
```

- **Which instances.** As in the table: one backend per `forward_latency` figure, every instance for
  `availability` (the client's requests may go to any of them). With several instances, the hover text tells their
  cycles apart only by cycle number; the instance is not shown.
- **Range.** `t_end_s` is the end of the point's last window in that figure (its last window start plus
  `FORWARD_BIN_MS / 1000`). Cycles before the figure's origin (the server starts earlier, and fills its
  MessageBuffer) or after its last window are left out.
- **Clock offset.** The Ingress usually runs on the servers' machine, so its origin and the GcEvents share one clock.
  The load generator runs on the client machine; the `availability` overlay then also contains the offset between
  the two machines' clocks, which is accepted (on synchronized cloud machines it is usually well below one
  window).
- **Drawing.** For each point with events, one extra line per subplot: a vertical segment at every event's `x`, from
  the smallest to the largest y plotted in that subplot (`0` to `1` in the AvailabilityPlot), thin and dotted, in the point's color, in the point's legend
  group (hiding the point hides its GC lines too) and without its own legend entry. Hovering over a segment shows
  `GC <cycle> at <x> s: <stw_start_ms> + <mark_ms> + <stw_end_ms> ms`.
- **Colors.** Points get fixed colors in point-id order from one palette, so a point's GC lines match its latency
  line.
- A point without GcEvents, or without `run_start_unix_ns` (a run made before it), is drawn without an overlay.

Worked example: origin `start = 1_700_000_001_000_000_000`, one instance, `t_end_s = 30.02`:

| `t_unix_ns` | `x` (s) | Kept | Check |
|---|---|---|---|
| 1_700_000_000_500_000_000 | -0.5 | no | before the first `/ping` |
| 1_700_000_001_000_000_000 | 0.0 | yes | `0 <= x` |
| 1_700_000_004_507_000_000 | 3.507 | yes | 3_507_000_000 ns / 1e9 |
| 1_700_000_031_100_000_000 | 30.1 | no | after `t_end_s` |

## Design specific to Python

Shared tool `implementation/scripts/` (tooling language Python 3.11+; see `AGENTS.md` "Shared tooling"). Identical on
every `impl/<lang>` branch. Plotting needs `plotly` (`python3 -m pip install -r implementation/scripts/requirements.txt`).
Tests: `python3 -B -m unittest discover -s implementation/scripts/tests -t implementation/scripts`.

### Python choices

- `all_points.csv` is written with the `csv` module (strings with commas get quoted). Floats are written with `repr`, and `None` becomes an empty field.
- `read_forward_log` splits each line on `,` and accepts it when it has at least five parts, reading only `parts[0:5]`, so the Ingress's appended `exec_ns` and `ewma_exec_ns` columns are ignored. `test_forward_log_with_appended_columns` checks a seven-column log with empty trailing fields and a truncated last line.
- StartSlackHistogram: one `FIGURES` entry with x `"start_slack"` dispatches to `draw_start_slack`. `read_start_slacks` finds `start_slack_ns` and `in_stall_window` by header name and returns `[]` for a CSV without the slack column. `start_slack_histogram` bins with Python's `//`, which floors for negative values as the design requires, and counts in a `dict`; `start_slack_lines` is pure (tested without plotly). `read_start_slacks` returns `(send_ns, start_slack_ns)` tuples; `failure_time_ms` reads `params.json` `freeze`, then `server_args`; `split_histograms` returns `(all, before, after)` with `None` for a missing side. With any split, `new_figure` gets three titles, each line is added only to the subplots it has a histogram for, and its legend entry is shown in the first of them (same `legendgroup`), so one click hides the point everywhere; `add_vline(..., row=1, col=c)` draws the deadline in each subplot. `StartSlackSplitTest` covers the split worked example and `failure_time_ms`. The deadline marker is `fig.add_vline(x=0, line_dash="dash")`, and the y-axis uses `rangemode="tozero"`. Tests: `StartSlackHistogramTest` (worked example; skipped, empty and truncated rows; a CSV without the column; a missing CSV; stale page removal).
- ExpectedWaitPlot: one `FIGURES` entry with x `"pick_time"` dispatches to `draw_expected_wait`. `read_pick_log` checks the header prefix `t_ns,server_id,outstanding,ewma_exec_ns` and reads the first four fields (`int`, `int`, `int`, `float` or `None`), stopping at the first malformed line. `expected_wait_series` accumulates `[sum, count]` per `t // (EXPECTED_WAIT_BIN_MS × 1_000_000)` in a `dict`; `expected_wait_lines` (pure, tested without plotly) also returns each point's `slo_ms / 1000` from `params.json`. Subplots are `new_figure(["server <id>", ...])`; each point's legend entry is shown in the first subplot it has a series in (same `legendgroup`), and `fig.add_hline(..., row=1, col=c)` draws the dashed SLO line per subplot. Tests: `ExpectedWaitPlotTest` (worked example, truncated file, a run without a PickLog, page content, stale page removal).
- FigurePages use `plotly`, imported lazily so the table can be built without it. `new_figure` is `make_subplots(rows=1, cols=n, subplot_titles=…)` with `autosize`, no fixed width, height `FIGURE_HEIGHT_PX` and the `plotly_white` template. The legend is `orientation="h"`, `x=0`/`xanchor="left"`, `yref="container"`, `y=0`/`yanchor="bottom"`: anchored to the bottom of the figure, so plotly grows the bottom margin to fit its rows and shrinks the plot area instead of overlapping it. Every line is a `go.Scatter` added by `add_line`, with `legendgroup` set to its label and the legend entry shown only in the first subplot, so one click hides the line in every subplot. Hover uses the template `label / x / y`. `save_page` calls `fig.write_html(path, include_plotlyjs="directory", default_width="100%", config={"responsive": True})`, so the figure takes the window width and redraws on resize; it writes `plotly.min.js` once into `plots/` and makes each page load it from there: pages open offline and stay small. The pages are not deleted by a re-plot of an older run that still has `.png` files; those are left as they are.
- A categorical x-axis is drawn at positions `0..k-1`, labelled with `tickvals`/`ticktext` in first-appearance order. A log y-axis (`update_yaxes(type="log")`) is applied by `set_log_y_if_positive` only when the subplot has points and every plotted y is above 0. `(0, 1)` limits are `range=[0, 1]`, and the QueueLengthPlot's y-axis uses `rangemode="tozero"`.
- Fractions use one helper, `_frac(name, denominator)`, for both `/ lg_scheduled` and `/ cx_sent`.
- `cx_offered_fraction` and `lb_imbalance` are computed by `cancel_offered_fraction(params)` and `lb_imbalance(ingress summary)` while building each row, and placed in the CSV right after `cx_accepted` (`DERIVED_AFTER`).
- A metric column may name several source files in order (`cx_*` read `ingress.summary.json`, then `canceller.summary.json`); the first file present is used, so runs made before the Ingress still plot. The normalized x of the ThroughputLatencyNormalizedPlot is `normalized_goodput(row)`. Both throughput figures share `throughput_latency_line(..., xvalue)`, with the x function looked up in `X_VALUES`.
- `FIGURES` entries carry their x source (`"x_key"` or `"lg_goodput"`). The ThroughputLatencyPlot line is built by the pure function `throughput_latency_line`, so its swept-order rule is unit-tested without `plotly`. Its x-axis is always numeric, so categorical tick labels are applied only to `x_key` figures.
- ForwardTimelinePlots: one `FIGURES` entry with x `"forward_time"` dispatches to `draw_forward_timelines`, which draws both `forward_latency` and `ewma_latency`. The binning is the pure function `forward_timelines(output_dir, done, swept_keys)`, returning `(file, y label, [(label, median series, p99 series)])`, so it is tested without plotly. Rows are tuples `(t_ns, server_id, outcome, latency_ns, ewma_ns)`. Bins are a `dict` keyed by `t_ns // 20_000_000`. Stale figures are found with `glob` on `forward_latency*.html` and `ewma_latency*.html`. Tests (`ForwardTimelinePlotsTest`) cover the worked example, the per-backend split, a point without ok rows, a missing file, a truncated line, and the files written or removed. `test_plots` also checks that each page loads the shared `plotly.min.js` instead of embedding it.
- GcOverlay: `forward_timelines` returns each line as `(label, median, p99, GcEvents or None, color index)`, the color index being the point's position among the points with a ForwardLog, so a point keeps its color in every figure. `gc_events(pdir, instances, start, t_end_s)` merges the instances' `server_<k>.gc.csv` (`read_gc_log`) and sorts by `x` (Python's sort is stable); `origin(pdir, summary_file)` reads the time origin. The `forward_latency` figures pass `[k]` and the Ingress summary; the AvailabilityPlot passes every instance and the load generator summary. `palette_color` takes `plotly.colors.qualitative.Plotly`. `add_gc_overlay` draws one `go.Scatter` per point and subplot whose `x`/`y` are `[x, x, None]` / `[lo, hi, None]` triples (a `None` breaks the line), dotted, opacity 0.6, in the point's legend group with no legend entry, and with the hover text in `text`. It is added after `update_traces` restyles the latency lines, so it keeps its dotted style. Tests: `GcOverlayTest` (worked example, missing file or start, the page's hover text).
- AvailabilityPlot: one `FIGURES` entry with x `"loadgen_time"` dispatches to `draw_availability`. `read_requests` finds the columns by the header names and keeps `(end_ns, send_ns, ok)` of rows with an `end_ns`. `availability_series` counts `[available, finished]` per window in a `dict` keyed by `end_ns // (AVAILABILITY_WINDOW_MS × 1_000_000)`, and `availability_lines` (pure, tested without plotly) takes `slo_ms` from `params.json` `loadgen_args` and the instance count from `server_instances`. The y-axis range is `[0, 1.02]` so a line at exactly 1 stays visible above the frame. The GC overlay spans `[0, 1]`. Tests: `AvailabilityPlotTest` (worked example, overlay from two instances, a point with nothing finished, a truncated file, stale page removal).
- v0.22.0: `availability_series` keys its windows by `send // w` (was `end // w`); the subplot title says "of send time". `test_worked_example` expects window 0 at 2/4.
- EstimateErrorCdf (v0.24.0; a histogram in v0.23.x): `read_estimate_errors`, `estimate_error_cdf` (sorted samples, `(err, i/n)`), `estimate_error_lines` and `draw_estimate_error` in `plotter.py`. `split_histograms` takes an optional histogram function (default `start_slack_histogram`), and both pages are drawn by the shared `draw_split_histograms`, whose `step=True` (EstimateErrorCdf) draws lines without markers with `line.shape = "hv"` and a y range of `[0, 1.02]`; the StartSlackHistogram output is unchanged. Tests: `EstimateErrorCdfTest` (worked example, ties, a CSV without `estimate_ns`).

### Traceability

Generated from the `# Design:` tags in the code by `implementation/spec_tools/tracegen.py` (see `AGENTS.md`). Each link points at the first code line after the tag.
Regenerate from the repository root with `python3 implementation/spec_tools/tracegen.py --lang Python --impl implementation/scripts --ext .py --comment '#' --write`.

<!-- trace:begin -->
| Design subsection | Implementation (file:line) |
|---|---|
| [PointTable](#pointtable) | [plotter.py:123](../../../implementation/scripts/benchrunner/plotter.py#L123), [test_plotter.py:35](../../../implementation/scripts/tests/test_plotter.py#L35), [test_plotter.py:57](../../../implementation/scripts/tests/test_plotter.py#L57), [test_plotter.py:138](../../../implementation/scripts/tests/test_plotter.py#L138) |
| [SweepPlots](#sweepplots) | [plotter.py:51](../../../implementation/scripts/benchrunner/plotter.py#L51), [plotter.py:67](../../../implementation/scripts/benchrunner/plotter.py#L67), [plotter.py:217](../../../implementation/scripts/benchrunner/plotter.py#L217), [plotter.py:222](../../../implementation/scripts/benchrunner/plotter.py#L222), [plotter.py:236](../../../implementation/scripts/benchrunner/plotter.py#L236), [plotter.py:245](../../../implementation/scripts/benchrunner/plotter.py#L245), [plotter.py:252](../../../implementation/scripts/benchrunner/plotter.py#L252), [plotter.py:259](../../../implementation/scripts/benchrunner/plotter.py#L259), [test_plotter.py:66](../../../implementation/scripts/tests/test_plotter.py#L66), [test_plotter.py:97](../../../implementation/scripts/tests/test_plotter.py#L97) |
| [ThroughputLatencyPlot](#throughputlatencyplot) | [plotter.py:63](../../../implementation/scripts/benchrunner/plotter.py#L63), [plotter.py:163](../../../implementation/scripts/benchrunner/plotter.py#L163), [test_plotter.py:87](../../../implementation/scripts/tests/test_plotter.py#L87) |
| [CancelOfferedFraction](#cancelofferedfraction) | [plotter.py:175](../../../implementation/scripts/benchrunner/plotter.py#L175), [test_plotter.py:107](../../../implementation/scripts/tests/test_plotter.py#L107) |
| [LbImbalance](#lbimbalance) | [plotter.py:190](../../../implementation/scripts/benchrunner/plotter.py#L190), [test_plotter.py:129](../../../implementation/scripts/tests/test_plotter.py#L129) |
| [ThroughputLatencyNormalizedPlot](#throughputlatencynormalizedplot) | [plotter.py:65](../../../implementation/scripts/benchrunner/plotter.py#L65), [plotter.py:202](../../../implementation/scripts/benchrunner/plotter.py#L202), [test_plotter.py:120](../../../implementation/scripts/tests/test_plotter.py#L120) |
| [QueueLengthPlot](#queuelengthplot) | [plotter.py:72](../../../implementation/scripts/benchrunner/plotter.py#L72), [plotter.py:328](../../../implementation/scripts/benchrunner/plotter.py#L328), [plotter.py:344](../../../implementation/scripts/benchrunner/plotter.py#L344), [plotter.py:358](../../../implementation/scripts/benchrunner/plotter.py#L358), [test_plotter.py:205](../../../implementation/scripts/tests/test_plotter.py#L205), [test_plotter.py:213](../../../implementation/scripts/tests/test_plotter.py#L213), [test_plotter.py:226](../../../implementation/scripts/tests/test_plotter.py#L226) |
| [ForwardTimelinePlots](#forwardtimelineplots) | [plotter.py:74](../../../implementation/scripts/benchrunner/plotter.py#L74), [plotter.py:383](../../../implementation/scripts/benchrunner/plotter.py#L383), [plotter.py:388](../../../implementation/scripts/benchrunner/plotter.py#L388), [plotter.py:492](../../../implementation/scripts/benchrunner/plotter.py#L492), [plotter.py:499](../../../implementation/scripts/benchrunner/plotter.py#L499), [plotter.py:515](../../../implementation/scripts/benchrunner/plotter.py#L515), [plotter.py:553](../../../implementation/scripts/benchrunner/plotter.py#L553), [test_plotter.py:263](../../../implementation/scripts/tests/test_plotter.py#L263), [test_plotter.py:281](../../../implementation/scripts/tests/test_plotter.py#L281), [test_plotter.py:294](../../../implementation/scripts/tests/test_plotter.py#L294), [test_plotter.py:321](../../../implementation/scripts/tests/test_plotter.py#L321) |
| [AvailabilityPlot](#availabilityplot) | [plotter.py:76](../../../implementation/scripts/benchrunner/plotter.py#L76), [plotter.py:655](../../../implementation/scripts/benchrunner/plotter.py#L655), [plotter.py:685](../../../implementation/scripts/benchrunner/plotter.py#L685), [plotter.py:689](../../../implementation/scripts/benchrunner/plotter.py#L689), [plotter.py:702](../../../implementation/scripts/benchrunner/plotter.py#L702), [plotter.py:789](../../../implementation/scripts/benchrunner/plotter.py#L789), [test_plotter.py:428](../../../implementation/scripts/tests/test_plotter.py#L428), [test_plotter.py:442](../../../implementation/scripts/tests/test_plotter.py#L442), [test_plotter.py:458](../../../implementation/scripts/tests/test_plotter.py#L458) |
| [CapacityBound](#capacitybound) | [plotter.py:732](../../../implementation/scripts/benchrunner/plotter.py#L732), [test_plotter.py:505](../../../implementation/scripts/tests/test_plotter.py#L505) |
| [StartSlackHistogram](#startslackhistogram) | [plotter.py:78](../../../implementation/scripts/benchrunner/plotter.py#L78), [plotter.py:819](../../../implementation/scripts/benchrunner/plotter.py#L819), [plotter.py:823](../../../implementation/scripts/benchrunner/plotter.py#L823), [plotter.py:851](../../../implementation/scripts/benchrunner/plotter.py#L851), [plotter.py:864](../../../implementation/scripts/benchrunner/plotter.py#L864), [plotter.py:873](../../../implementation/scripts/benchrunner/plotter.py#L873), [plotter.py:886](../../../implementation/scripts/benchrunner/plotter.py#L886), [plotter.py:901](../../../implementation/scripts/benchrunner/plotter.py#L901), [plotter.py:911](../../../implementation/scripts/benchrunner/plotter.py#L911), [test_plotter.py:539](../../../implementation/scripts/tests/test_plotter.py#L539), [test_plotter.py:549](../../../implementation/scripts/tests/test_plotter.py#L549), [test_plotter.py:585](../../../implementation/scripts/tests/test_plotter.py#L585), [test_plotter.py:596](../../../implementation/scripts/tests/test_plotter.py#L596) |
| [EstimateErrorCdf](#estimateerrorcdf) | [plotter.py:80](../../../implementation/scripts/benchrunner/plotter.py#L80), [plotter.py:911](../../../implementation/scripts/benchrunner/plotter.py#L911), [plotter.py:944](../../../implementation/scripts/benchrunner/plotter.py#L944), [plotter.py:972](../../../implementation/scripts/benchrunner/plotter.py#L972), [plotter.py:980](../../../implementation/scripts/benchrunner/plotter.py#L980), [plotter.py:995](../../../implementation/scripts/benchrunner/plotter.py#L995), [test_plotter.py:668](../../../implementation/scripts/tests/test_plotter.py#L668), [test_plotter.py:694](../../../implementation/scripts/tests/test_plotter.py#L694) |
| [InflightQueuePlot](#inflightqueueplot) | [plotter.py:84](../../../implementation/scripts/benchrunner/plotter.py#L84), [plotter.py:410](../../../implementation/scripts/benchrunner/plotter.py#L410), [plotter.py:415](../../../implementation/scripts/benchrunner/plotter.py#L415), [plotter.py:435](../../../implementation/scripts/benchrunner/plotter.py#L435), [plotter.py:449](../../../implementation/scripts/benchrunner/plotter.py#L449), [plotter.py:468](../../../implementation/scripts/benchrunner/plotter.py#L468), [test_plotter.py:175](../../../implementation/scripts/tests/test_plotter.py#L175), [test_plotter.py:191](../../../implementation/scripts/tests/test_plotter.py#L191) |
| [ExpectedWaitPlot](#expectedwaitplot) | [plotter.py:82](../../../implementation/scripts/benchrunner/plotter.py#L82), [plotter.py:1004](../../../implementation/scripts/benchrunner/plotter.py#L1004), [plotter.py:1009](../../../implementation/scripts/benchrunner/plotter.py#L1009), [plotter.py:1032](../../../implementation/scripts/benchrunner/plotter.py#L1032), [plotter.py:1046](../../../implementation/scripts/benchrunner/plotter.py#L1046), [plotter.py:1066](../../../implementation/scripts/benchrunner/plotter.py#L1066), [test_plotter.py:605](../../../implementation/scripts/tests/test_plotter.py#L605), [test_plotter.py:624](../../../implementation/scripts/tests/test_plotter.py#L624) |
| [GcOverlay](#gcoverlay) | [plotter.py:585](../../../implementation/scripts/benchrunner/plotter.py#L585), [plotter.py:589](../../../implementation/scripts/benchrunner/plotter.py#L589), [plotter.py:608](../../../implementation/scripts/benchrunner/plotter.py#L608), [plotter.py:614](../../../implementation/scripts/benchrunner/plotter.py#L614), [plotter.py:630](../../../implementation/scripts/benchrunner/plotter.py#L630), [plotter.py:637](../../../implementation/scripts/benchrunner/plotter.py#L637), [test_plotter.py:350](../../../implementation/scripts/tests/test_plotter.py#L350), [test_plotter.py:372](../../../implementation/scripts/tests/test_plotter.py#L372), [test_plotter.py:458](../../../implementation/scripts/tests/test_plotter.py#L458) |
<!-- trace:end -->
