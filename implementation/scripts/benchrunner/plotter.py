# Tooling language: Python 3.11+ (shared tool implementation/scripts)
# Source: abstraction/benchmark_runner/result_plotter/design.md (result_plotter v0.26.1)
"""PointTable (all_points.csv), SweepPlots, ThroughputLatencyPlot, QueueLengthPlot and ForwardTimelinePlots,
drawn as interactive HTML FigurePages with plotly."""

import csv
import glob
import json
import os

# API: abstraction/benchmark_runner/result_plotter/api.md#pointrow
METRIC_COLUMNS = [
    ("lg_scheduled", "loadgen.summary.json", ["counts", "scheduled"]),
    ("lg_sent", "loadgen.summary.json", ["counts", "sent"]),
    ("lg_ok", "loadgen.summary.json", ["counts", "ok"]),
    ("lg_rejected", "loadgen.summary.json", ["counts", "rejected"]),
    ("lg_cancelled", "loadgen.summary.json", ["counts", "cancelled"]),
    ("lg_dropped", "loadgen.summary.json", ["counts", "dropped"]),
    ("lg_error", "loadgen.summary.json", ["counts", "error"]),
    ("lg_not_sent", "loadgen.summary.json", ["counts", "not_sent"]),
    ("lg_copies_sent", "loadgen.summary.json", ["counts", "copies_sent"]),
    ("lg_offered_rate", "loadgen.summary.json", ["rates_per_s", "offered"]),
    ("lg_goodput", "loadgen.summary.json", ["rates_per_s", "goodput"]),
    ("e2e_p50_us", "loadgen.summary.json", ["e2e_latency_us", "p50"]),
    ("e2e_p99_us", "loadgen.summary.json", ["e2e_latency_us", "p99"]),
    ("e2e_p999_us", "loadgen.summary.json", ["e2e_latency_us", "p999"]),
    ("service_p50_us", "loadgen.summary.json", ["service_latency_us", "p50"]),
    ("service_p99_us", "loadgen.summary.json", ["service_latency_us", "p99"]),
    ("cx_sent", ("ingress.summary.json", "canceller.summary.json"), ["counts", "sent"]),
    ("cx_accepted", ("ingress.summary.json", "canceller.summary.json"), ["counts", "accepted"]),
    ("srv_cancelled_before_processing", "server_counters.json", ["cancelled_before_processing"]),
    ("srv_cancelled_during_processing", "server_counters.json", ["cancelled_during_processing"]),
    ("srv_completed_before_cancel", "server_counters.json", ["completed_before_cancel"]),
]


def _frac(name, den_name="lg_scheduled"):
    """name / den_name; empty when the denominator is empty or 0."""
    def value(row):
        num, den = row.get(name), row.get(den_name)
        return None if num is None or not den else num / den
    return value


def _col(name):
    return lambda row: row.get(name)


# Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
# (file name, x, [(subplot title, value of a row)], y scale, y limits); x is "x_key" or a metric column
E2E = [("e2e_p50_us", _col("e2e_p50_us")), ("e2e_p99_us", _col("e2e_p99_us")), ("e2e_p999_us", _col("e2e_p999_us"))]
FIGURES = [
    ("latency_e2e", "x_key", E2E, "log", None),
    ("goodput", "x_key", [("lg_goodput", _col("lg_goodput"))], "linear", None),
    ("outcomes", "x_key", [(f"{m} / lg_scheduled", _frac(m))
                           for m in ("lg_ok", "lg_rejected", "lg_cancelled", "lg_dropped", "lg_error",
                                     "lg_not_sent")],
     "linear", (0, 1)),
    ("server_counters", "x_key", [(m, _col(m)) for m in ("srv_cancelled_before_processing",
                                                         "srv_cancelled_during_processing",
                                                         "srv_completed_before_cancel")], "linear", None),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#throughputlatencyplot
    ("throughput_latency", "lg_goodput", E2E, "log", None),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#throughputlatencynormalizedplot
    ("throughput_latency_normalized", "lg_goodput_normalized", E2E, "log", None),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
    ("server_counters_normalized", "x_key", [(f"{m} / cx_sent", _frac(m, "cx_sent"))
                                             for m in ("srv_cancelled_before_processing",
                                                       "srv_cancelled_during_processing",
                                                       "srv_completed_before_cancel")], "linear", (0, 1)),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#queuelengthplot
    ("queue_length", "time", [], "linear", None),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#forwardtimelineplots
    ("forward_latency", "forward_time", [], "log", None),  # also draws ewma_latency
    # Design: abstraction/benchmark_runner/result_plotter/design.md#availabilityplot
    ("availability", "loadgen_time", [], "linear", (0, 1)),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
    ("start_slack", "start_slack", [], "linear", None),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#estimateerrorcdf
    ("estimate_error", "estimate_error", [], "linear", (0, 1)),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#expectedwaitplot
    ("expected_wait", "pick_time", [], "linear", None),
    # Design: abstraction/benchmark_runner/result_plotter/design.md#inflightqueueplot
    ("inflight_queue", "inflight_time", [], "linear", None),
]
X_LABELS = {"lg_goodput": "lg_goodput (requests/s)",
            "lg_goodput_normalized": "lg_goodput / (1 - cx_offered_fraction) (requests/s)"}
# Derived PointTable columns, placed right after cx_accepted (api.md#pointrow).
DERIVED_AFTER = {"cx_accepted": ["cx_offered_fraction", "lb_imbalance"]}


class NothingToPlot(Exception):
    """No point is done yet."""


def _read_json(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, json.JSONDecodeError):
        return None


def _dig(doc, keys):
    for k in keys:
        if not isinstance(doc, dict) or k not in doc:
            return None
        doc = doc[k]
    return doc


def _cell(v):
    if v is None:
        return ""
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, float):
        return repr(v)
    return str(v)


# Design: abstraction/benchmark_runner/result_plotter/design.md#pointtable
def build_table(output_dir):
    rows, swept_keys = [], None
    for pdir in sorted(glob.glob(os.path.join(output_dir, "points", "point_*"))):
        params = _read_json(os.path.join(pdir, "params.json"))
        if params is None:
            continue
        if swept_keys is None:
            swept_keys = list(params["swept"])
        status = "done" if os.path.exists(os.path.join(pdir, "done")) else \
            "failed" if os.path.exists(os.path.join(pdir, "failed")) else "pending"
        row = {"point": params["id"], "status": status, **params["swept"]}
        docs = {}
        for column, sources, keys in METRIC_COLUMNS:
            for source in (sources if isinstance(sources, tuple) else (sources,)):  # first file present wins
                if source not in docs:
                    docs[source] = _read_json(os.path.join(pdir, source))
                if docs[source] is not None:
                    break
            row[column] = _dig(docs[source], keys)
        row["cx_offered_fraction"] = cancel_offered_fraction(params)
        row["lb_imbalance"] = lb_imbalance(_read_json(os.path.join(pdir, "ingress.summary.json")))
        rows.append(row)
    swept_keys = swept_keys or []
    metric_header = []
    for c, _, _ in METRIC_COLUMNS:
        metric_header += [c] + DERIVED_AFTER.get(c, [])
    header = ["point", "status"] + swept_keys + metric_header
    with open(os.path.join(output_dir, "all_points.csv"), "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(header)
        for row in rows:
            w.writerow([_cell(row.get(c)) for c in header])
    return rows, swept_keys


def _is_number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


# Design: abstraction/benchmark_runner/result_plotter/design.md#throughputlatencyplot
def throughput_latency_line(members, x_key, position, value, xvalue=lambda r: r.get("lg_goodput")):
    """(x, metric) points of one series, joined in swept order, not sorted by x. x is goodput by default."""
    kept = [r for r in members if xvalue(r) is not None and value(r) is not None]
    kept.sort(key=lambda r: position[r[x_key]])
    return [(xvalue(r), value(r)) for r in kept]


def _number(v):
    return v if isinstance(v, (int, float)) and not isinstance(v, bool) else None


# Design: abstraction/benchmark_runner/result_plotter/design.md#cancelofferedfraction
def cancel_offered_fraction(params):
    """cancel_rate / global_rate from params.json; None when undefined."""
    if "ingress_args" in params:
        c = _number(dict(params["ingress_args"]).get("cancel_rate", 0))  # Ingress default: no cancels
    elif params.get("canceller_args") is None:  # a run made before the Ingress, canceller disabled
        return None
    else:
        c = _number(dict(params["canceller_args"]).get("cancel_rate"))
    g = _number(dict(params.get("loadgen_args") or []).get("global_rate"))
    if c is None or g is None or g == 0:
        return None
    return float(c) / float(g)


# Design: abstraction/benchmark_runner/result_plotter/design.md#lbimbalance
def lb_imbalance(summary):
    """max/min of the backends' forwarded counts; None with < 2 backends or a zero count."""
    backends = (summary or {}).get("backends") or []
    if len(backends) < 2:
        return None
    f = [b.get("forwarded") for b in backends]
    if not all(_number(x) is not None for x in f) or min(f) == 0:
        return None
    return max(f) / min(f)


# Design: abstraction/benchmark_runner/result_plotter/design.md#throughputlatencynormalizedplot
def normalized_goodput(row):
    """lg_goodput / (1 - cx_offered_fraction); empty fraction counts as 0, fraction >= 1 is undefined."""
    g = row.get("lg_goodput")
    if g is None:
        return None
    f = row.get("cx_offered_fraction") or 0.0
    if f >= 1:
        return None
    return g / (1 - f)


X_VALUES = {"lg_goodput": lambda r: r.get("lg_goodput"), "lg_goodput_normalized": normalized_goodput}


# Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
FIGURE_HEIGHT_PX = 600  # FigurePage: fixed height; the width follows the browser window
HOVER = "%{fullData.name}<br>x=%{x}<br>y=%{y}<extra></extra>"


# Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
def new_figure(titles):
    """One row of subplots, titles above them, one shared legend."""
    from plotly.subplots import make_subplots
    fig = make_subplots(rows=1, cols=len(titles), subplot_titles=titles)
    # FigurePage Legend below: horizontal, left-aligned, under the subplots; plotly
    # grows the bottom margin to fit the legend's rows.
    fig.update_layout(autosize=True, height=FIGURE_HEIGHT_PX, template="plotly_white",
                      legend=dict(font=dict(size=10), orientation="h", x=0, xanchor="left",
                                  yref="container", y=0, yanchor="bottom"),
                      margin=dict(l=60, r=20))
    return fig


# Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
def add_line(fig, col, xs, ys, label, mode, first_col, color=None):
    """One line in subplot col; its legend entry (shown once) toggles it in every subplot."""
    import plotly.graph_objects as go
    fig.add_trace(go.Scatter(x=list(xs), y=list(ys), name=label, mode=mode, legendgroup=label,
                             showlegend=first_col, hovertemplate=HOVER,
                             marker=dict(size=5, color=color), line=dict(color=color)), row=1, col=col)


# Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
def set_log_y_if_positive(fig, col, ys):
    """Log y only when the subplot has points and every y is above 0."""
    if ys and all(y > 0 for y in ys):
        fig.update_yaxes(type="log", row=1, col=col)


# Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
def save_page(fig, path):
    """Writes the FigurePage; plotly.min.js is written once next to it, so pages open offline."""
    fig.write_html(path, include_plotlyjs="directory", full_html=True, default_width="100%",
                   config={"responsive": True})


# Design: abstraction/benchmark_runner/result_plotter/design.md#sweepplots
def plot(output_dir):
    rows, swept_keys = build_table(output_dir)
    done = [r for r in rows if r["status"] == "done"]
    if not done:
        raise NothingToPlot("no point is done")
    x_key, series_keys = (swept_keys[0], swept_keys[1:]) if swept_keys else ("point", [])
    xs = [r[x_key] for r in done]
    numeric = all(_is_number(x) for x in xs)
    if numeric:
        position = {x: x for x in xs}
        ticks = None
    else:
        order = list(dict.fromkeys(_cell(x) for x in xs))
        position = {x: order.index(_cell(x)) for x in xs}
        ticks = order
    series = {}
    for r in done:
        series.setdefault(tuple(r[k] for k in series_keys), []).append(r)

    def label(combo):
        return ", ".join(f"{k}={_cell(v)}" for k, v in zip(series_keys, combo)) or "all"

    os.makedirs(os.path.join(output_dir, "plots"), exist_ok=True)
    for name, x, metrics, yscale, ylim in FIGURES:
        if x == "time":  # QueueLengthPlot
            draw_queue_length(output_dir, done, swept_keys)
            continue
        if x == "loadgen_time":  # AvailabilityPlot
            draw_availability(output_dir, done, swept_keys)
            continue
        if x == "pick_time":  # ExpectedWaitPlot
            draw_expected_wait(output_dir, done, swept_keys)
            continue
        if x == "start_slack":  # StartSlackHistogram
            draw_start_slack(output_dir, done, swept_keys)
            continue
        if x == "estimate_error":  # EstimateErrorCdf
            draw_estimate_error(output_dir, done, swept_keys)
            continue
        if x == "forward_time":  # ForwardTimelinePlots
            draw_forward_timelines(output_dir, done, swept_keys)
            continue
        if x == "inflight_time":  # InflightQueuePlot
            draw_inflight_queue(output_dir, done, swept_keys)
            continue
        fig = new_figure([title for title, _ in metrics])
        for col, (title, value) in enumerate(metrics, start=1):
            ys = []
            for combo, members in series.items():
                if x == "x_key":
                    pts = sorted((position[r[x_key]], value(r)) for r in members if value(r) is not None)
                else:  # ThroughputLatencyPlot and ThroughputLatencyNormalizedPlot
                    pts = throughput_latency_line(members, x_key, position, value, X_VALUES[x])
                if pts:
                    add_line(fig, col, (p[0] for p in pts), (p[1] for p in pts), label(combo), "lines+markers",
                             col == 1)
                    ys += [p[1] for p in pts]
            fig.update_xaxes(title_text=x_key if x == "x_key" else X_LABELS[x], row=1, col=col)
            if yscale == "log":
                set_log_y_if_positive(fig, col, ys)
            if ylim:
                fig.update_yaxes(range=list(ylim), row=1, col=col)
            if ticks is not None and x == "x_key":
                fig.update_xaxes(tickvals=list(range(len(ticks))), ticktext=ticks, row=1, col=col)
        fig.update_layout(title_text=name, showlegend=len(series) > 1)
        save_page(fig, os.path.join(output_dir, "plots", f"{name}.html"))


# Design: abstraction/benchmark_runner/result_plotter/design.md#queuelengthplot
def read_queue_log(path):
    """QueueLengthLog rows [(t_ms, queue_len)], or None if the file is missing."""
    if not os.path.exists(path):
        return None
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().split("\n")
    for line in lines[1:]:  # after the header t_ms,queue_len
        parts = line.split(",")
        if len(parts) != 2 or not (parts[0].isdigit() and parts[1].isdigit()):
            break  # e.g. a truncated last line, or the final empty string
        rows.append((int(parts[0]), int(parts[1])))
    return rows


# Design: abstraction/benchmark_runner/result_plotter/design.md#queuelengthplot
def point_queue_series(pdir, params):
    """[(x_s, summed queue_len)] aligned by row index, or None."""
    instances = params.get("server_instances") or 1  # runs made before server instances
    logs = [read_queue_log(os.path.join(pdir, f"server_{k}.queue.csv")) for k in range(instances)]
    logs = [log for log in logs if log is not None]
    if not logs:
        return None
    m = min(len(log) for log in logs)
    if m == 0:
        return None
    return [(logs[0][i][0] / 1000, sum(log[i][1] for log in logs)) for i in range(m)]


# Design: abstraction/benchmark_runner/result_plotter/design.md#queuelengthplot
def draw_queue_length(output_dir, done, swept_keys):
    path = os.path.join(output_dir, "plots", "queue_length.html")
    lines = []
    for row in sorted(done, key=lambda r: int(r["point"])):
        pdir = os.path.join(output_dir, "points", f"point_{int(row['point']):04d}")
        params = _read_json(os.path.join(pdir, "params.json")) or {}
        series = point_queue_series(pdir, params)
        if series is None:
            continue
        label = ", ".join(f"{k}={_cell(row[k])}" for k in swept_keys) or f"point {row['point']}"
        lines.append((label, series))
    if not lines:
        if os.path.exists(path):
            os.remove(path)
        return
    fig = new_figure(["queue_length"])
    for label, series in lines:
        add_line(fig, 1, (p[0] for p in series), (p[1] for p in series), label, "lines", True)
    fig.update_xaxes(title_text="time since server start (s)")
    fig.update_yaxes(title_text="queue_len (waiting jobs, all instances)", rangemode="tozero")
    fig.update_layout(showlegend=len(lines) > 1)
    save_page(fig, path)


# Design: abstraction/benchmark_runner/result_plotter/design.md#forwardtimelineplots
FORWARD_BIN_MS = 20
FORWARD_HEADER = "t_ns,server_id,outcome,latency_ns,ewma_latency_ns"


# Design: abstraction/benchmark_runner/result_plotter/design.md#forwardtimelineplots
def read_forward_log(path):
    """ForwardLog rows [(t_ns, server_id, outcome, latency_ns, ewma_ns)] from the first five columns
    (later ones, such as exec_ns and ewma_exec_ns, are ignored), or None if the file is missing."""
    if not os.path.exists(path):
        return None
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().split("\n")
    for line in lines[1:]:  # after the header
        parts = line.split(",")
        if len(parts) < 5 or not (parts[0].isdigit() and parts[1].isdigit() and parts[3].isdigit()) \
                or not parts[2]:
            break  # e.g. a truncated last line, or the final empty string
        try:
            ewma = float(parts[4])
        except ValueError:
            break
        rows.append((int(parts[0]), int(parts[1]), parts[2], int(parts[3]), ewma))
    return rows


# Design: abstraction/benchmark_runner/result_plotter/design.md#inflightqueueplot
QUEUE_ENTER = ("queued", "retry_waiting")
QUEUE_LEAVE = ("sent", "retry_sent", "dropped", "gone", "retry_gone")


# Design: abstraction/benchmark_runner/result_plotter/design.md#inflightqueueplot
def read_wait_events(path):
    """[(t_ns, +1 | -1)] from the wait-queue trace, or None if the file is missing."""
    if not os.path.exists(path):
        return None
    out = []
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().split("\n")
    for line in lines[1:]:  # after the header
        parts = line.split(",")
        if len(parts) < 4 or not (parts[0].isdigit() and parts[3].lstrip("-").isdigit()):
            break  # e.g. a truncated last line, or the final empty string
        event = parts[2]
        if event in QUEUE_ENTER:
            out.append((int(parts[0]), 1))
        elif event in QUEUE_LEAVE and not (event == "dropped" and int(parts[3]) == 0):
            out.append((int(parts[0]), -1))  # a "dropped" with wait 0 never waited (admission drop)
    return out


# Design: abstraction/benchmark_runner/result_plotter/design.md#inflightqueueplot
def step_series(events):
    """[(x_s, y)] of the running sum of the deltas, all deltas of one instant applied at once, floored at 0."""
    totals = {}
    for t, d in events:
        totals[t] = totals.get(t, 0) + d
    y = 0
    out = [(0.0, 0)]
    for t in sorted(totals):
        y = max(0, y + totals[t])
        out.append((t / 1e9, y))
    return out


# Design: abstraction/benchmark_runner/result_plotter/design.md#inflightqueueplot
def point_inflight_series(pdir):
    """[(name, [(x_s, y)])]: in flight per backend (ForwardLog) and waiting in the Ingress queue, or None."""
    forwards = read_forward_log(os.path.join(pdir, "ingress.forwards.csv"))
    waits = read_wait_events(os.path.join(pdir, "ingress.peak_ewma_queue.csv"))
    if forwards is None and waits is None:
        return None
    lines = []
    for k in sorted({r[1] for r in forwards or []}):
        events = []
        for t, sid, _, latency, _ in forwards:
            if sid == k:
                events += [(max(0, t - latency), 1), (t, -1)]
        lines.append((f"in flight at server {k}", step_series(events)))
    if waits is not None:
        lines.append(("waiting in Ingress queue", step_series(waits)))
    return lines


# Design: abstraction/benchmark_runner/result_plotter/design.md#inflightqueueplot
def draw_inflight_queue(output_dir, done, swept_keys):
    path = os.path.join(output_dir, "plots", "inflight_queue.html")
    lines = []
    for row in sorted(done, key=lambda r: int(r["point"])):
        series = point_inflight_series(os.path.join(output_dir, "points", f"point_{int(row['point']):04d}"))
        if series is None:
            continue
        label = ", ".join(f"{k}={_cell(row[k])}" for k in swept_keys) or f"point {row['point']}"
        lines += [(f"{label}: {name}", s) for name, s in series]
    if not lines:
        if os.path.exists(path):
            os.remove(path)
        return
    fig = new_figure(["inflight_queue"])
    for label, series in lines:
        add_line(fig, 1, (p[0] for p in series), (p[1] for p in series), label, "lines", True)
    fig.update_traces(line_shape="hv")
    fig.update_xaxes(title_text="time since Ingress start (s)")
    fig.update_yaxes(title_text="requests", rangemode="tozero")
    fig.update_layout(showlegend=True)
    save_page(fig, path)


# Design: abstraction/benchmark_runner/result_plotter/design.md#forwardtimelineplots
def percentile(values, q):
    """Nearest rank: rank = ceil(q * n / 100), in integers; values not empty."""
    v = sorted(values)
    return v[(q * len(v) + 99) // 100 - 1]


# Design: abstraction/benchmark_runner/result_plotter/design.md#forwardtimelineplots
def bin_series(rows, value, q):
    """[(bin start s, percentile q of value(row) in ms)] for the non-empty bins, in increasing order."""
    bins = {}
    for r in rows:
        bins.setdefault(r[0] // (FORWARD_BIN_MS * 1_000_000), []).append(value(r))
    return [(b * FORWARD_BIN_MS / 1000, percentile(bins[b], q) / 1e6) for b in sorted(bins)]


# (figure name, rows kept, value of a row, y label)
FIGURES_FWD = [
    ("forward_latency", lambda rows: [r for r in rows if r[2] == "ok"], lambda r: r[3], "ok forward latency (ms)"),
    ("ewma_latency", lambda rows: rows, lambda r: r[4], "EwmaLatency (ms)"),
]


# Design: abstraction/benchmark_runner/result_plotter/design.md#forwardtimelineplots
def forward_timelines(output_dir, done, swept_keys):
    """[(file name, y label, [(label, median series, p99 series, GcEvents | None, color index)])] for every
    figure that has a line."""
    logs = []
    for row in sorted(done, key=lambda r: int(r["point"])):
        pdir = os.path.join(output_dir, "points", f"point_{int(row['point']):04d}")
        rows = read_forward_log(os.path.join(pdir, "ingress.forwards.csv"))
        if rows is None:
            continue
        summary = _read_json(os.path.join(pdir, "ingress.summary.json"))
        if summary is not None and summary.get("backends"):
            b = len(summary["backends"])
        else:
            b = 1 + max((r[1] for r in rows), default=0)
        label = ", ".join(f"{k}={_cell(row[k])}" for k in swept_keys) or f"point {row['point']}"
        logs.append((label, b, rows, pdir, len(logs)))  # len(logs): the point's fixed color index
    b_max = max((log[1] for log in logs), default=0)
    figures = []
    for name, select, value, ylabel in FIGURES_FWD:
        targets = [(name, None)] if b_max == 1 else [(f"{name}_server_{k}", k) for k in range(b_max)]
        for file, k in targets:
            lines = []
            for label, _, rows, pdir, color in logs:
                r = select(rows if k is None else [x for x in rows if x[1] == k])
                if r:
                    med, p99 = bin_series(r, value, 50), bin_series(r, value, 99)
                    gc = None
                    if name == "forward_latency":  # GcOverlay
                        t_end_s = max(med[-1][0], p99[-1][0]) + FORWARD_BIN_MS / 1000
                        gc = gc_events(pdir, [0 if k is None else k], origin(pdir, "ingress.summary.json"),
                                       t_end_s)
                    lines.append((label, med, p99, gc, color))
            if lines:
                figures.append((file, ylabel, lines))
    return figures


# Design: abstraction/benchmark_runner/result_plotter/design.md#forwardtimelineplots
def draw_forward_timelines(output_dir, done, swept_keys):
    plots = os.path.join(output_dir, "plots")
    produced = set()
    for file, ylabel, lines in forward_timelines(output_dir, done, swept_keys):
        fig = new_figure([f"median per {FORWARD_BIN_MS} ms", f"p99 per {FORWARD_BIN_MS} ms"])
        ys_by_col = {}
        for col in (1, 2):
            ys = []
            for line in lines:
                s = line[col]
                add_line(fig, col, (p[0] for p in s), (p[1] for p in s), line[0], "lines+markers", col == 1,
                         color=palette_color(line[4]))
                ys += [p[1] for p in s]
            fig.update_xaxes(title_text="time since first /ping at the Ingress (s)", row=1, col=col)
            fig.update_yaxes(title_text=ylabel, row=1, col=col)
            set_log_y_if_positive(fig, col, ys)
            ys_by_col[col] = ys
        fig.update_traces(marker=dict(size=3), line=dict(width=1))
        for col in (1, 2):  # GcOverlay, after the restyle so it keeps its own dotted line
            for line in lines:
                if line[3]:
                    add_gc_overlay(fig, col, line[3], line[0], palette_color(line[4]), ys_by_col[col])
        fig.update_layout(title_text=file, showlegend=len(lines) > 1)
        save_page(fig, os.path.join(plots, f"{file}.html"))
        produced.add(f"{file}.html")
    for path in glob.glob(os.path.join(plots, "forward_latency*.html")) + \
            glob.glob(os.path.join(plots, "ewma_latency*.html")):
        if os.path.basename(path) not in produced:
            os.remove(path)  # stale figure


# Design: abstraction/benchmark_runner/result_plotter/design.md#gcoverlay
GC_HEADER = "t_unix_ns,cycle,stw_start_ms,mark_ms,stw_end_ms"


# Design: abstraction/benchmark_runner/result_plotter/design.md#gcoverlay
def read_gc_log(path):
    """GcEvents rows [(t_unix_ns, cycle, stw_start_ms, mark_ms, stw_end_ms)], or None if the file is missing."""
    if not os.path.exists(path):
        return None
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().split("\n")
    for line in lines[1:]:  # after the header
        parts = line.split(",")
        if len(parts) < 5 or not (parts[0].isdigit() and parts[1].isdigit()):
            break  # e.g. a truncated last line, or the final empty string
        try:
            rows.append((int(parts[0]), int(parts[1]), float(parts[2]), float(parts[3]), float(parts[4])))
        except ValueError:
            break
    return rows


# Design: abstraction/benchmark_runner/result_plotter/design.md#gcoverlay
def origin(pdir, summary_file):
    """run_start_unix_ns of pdir/<summary_file>, or None if missing or 0."""
    return (_read_json(os.path.join(pdir, summary_file)) or {}).get("run_start_unix_ns") or None


# Design: abstraction/benchmark_runner/result_plotter/design.md#gcoverlay
def gc_events(pdir, instances, start, t_end_s):
    """[(x_s, cycle, stw_start_ms, mark_ms, stw_end_ms)] of the instances within [0, t_end_s] of start, or None."""
    logs = [read_gc_log(os.path.join(pdir, f"server_{k}.gc.csv")) for k in instances]
    logs = [log for log in logs if log is not None]
    if not logs or not start:
        return None
    events = []
    for log in logs:  # instance order, then file order
        for t, c, a, m, b in log:
            x = (t - start) / 1e9  # integer difference first, then one division
            if 0 <= x <= t_end_s:
                events.append((x, c, a, m, b))
    return sorted(events, key=lambda e: e[0])  # stable


# Design: abstraction/benchmark_runner/result_plotter/design.md#gcoverlay
def palette_color(i):
    """The fixed color of the i-th point (point-id order)."""
    from plotly.colors import qualitative
    return qualitative.Plotly[i % len(qualitative.Plotly)]


# Design: abstraction/benchmark_runner/result_plotter/design.md#gcoverlay
def add_gc_overlay(fig, col, events, label, color, ys):
    """One trace: a dotted vertical segment per GcEvent from the subplot's smallest to largest y."""
    import plotly.graph_objects as go
    if not ys:
        return
    lo, hi = min(ys), max(ys)
    xs, yv, text = [], [], []
    for x, c, a, m, b in events:
        hover = f"GC {c} at {x:.3f} s: {a:g} + {m:g} + {b:g} ms"
        xs += [x, x, None]
        yv += [lo, hi, None]
        text += [hover, hover, None]
    fig.add_trace(go.Scatter(x=xs, y=yv, mode="lines", name=f"GC ({label})", legendgroup=label, showlegend=False,
                             line=dict(color=color, width=1, dash="dot"), opacity=0.6, text=text,
                             hovertemplate="%{text}<extra></extra>"), row=1, col=col)


# Design: abstraction/benchmark_runner/result_plotter/design.md#availabilityplot
def read_requests(path):
    """[(end_ns, send_ns, ok)] of the finished rows of a Requests CSV, or None if the file is missing.
    StallWindowRequests (in_stall_window = 1) are skipped; a CSV without that column has none."""
    if not os.path.exists(path):
        return None
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        header = f.readline().rstrip("\n").split(",")
        try:
            i_out, i_send, i_end = header.index("outcome"), header.index("send_ns"), header.index("end_ns")
        except ValueError:
            return []
        i_stall = header.index("in_stall_window") if "in_stall_window" in header else None
        for line in f:
            parts = line.rstrip("\n").split(",")
            if len(parts) != len(header):
                break  # e.g. a truncated last line
            end = parts[i_end]
            if not end:
                continue  # not_sent
            if i_stall is not None and parts[i_stall] == "1":
                continue  # StallWindowRequest
            try:
                rows.append((int(end), int(parts[i_send]), parts[i_out] == "ok"))
            except ValueError:
                break
    return rows


# Design: abstraction/benchmark_runner/result_plotter/design.md#availabilityplot
AVAILABILITY_WINDOW_MS = 1000


# Design: abstraction/benchmark_runner/result_plotter/design.md#availabilityplot
def availability_series(rows, slo_ns):
    """[(window centre s, available / finished)] for the non-empty 1 s windows of send_ns, in order."""
    w = AVAILABILITY_WINDOW_MS * 1_000_000
    windows = {}
    for end, send, ok in rows:
        n = windows.setdefault(send // w, [0, 0])  # grouped by send time
        n[1] += 1
        if ok and end - send <= slo_ns:
            n[0] += 1
    return [((b + 0.5) * AVAILABILITY_WINDOW_MS / 1000, windows[b][0] / windows[b][1]) for b in sorted(windows)]


# Design: abstraction/benchmark_runner/result_plotter/design.md#availabilityplot
def availability_lines(output_dir, done, swept_keys):
    """[(label, series, GcEvents | None, CapacityBound | None, color index)] for the done points that have finished
    requests."""
    lines = []
    for row in sorted(done, key=lambda r: int(r["point"])):
        pdir = os.path.join(output_dir, "points", f"point_{int(row['point']):04d}")
        params = _read_json(os.path.join(pdir, "params.json")) or {}
        slo_ms = dict((k, v) for k, v in params.get("loadgen_args") or []).get("slo_ms")
        rows = read_requests(os.path.join(pdir, "loadgen.requests.csv"))
        if not rows or slo_ms is None:
            continue
        s = availability_series(rows, round(slo_ms * 1_000_000))
        t_end_s = s[-1][0] + AVAILABILITY_WINDOW_MS / 2000
        instances = range(params.get("server_instances") or 1)
        gc = gc_events(pdir, instances, origin(pdir, "loadgen.summary.json"), t_end_s)  # GcOverlay
        label = ", ".join(f"{k}={_cell(row[k])}" for k in swept_keys) or f"point {row['point']}"
        lines.append((label, s, gc, capacity_bound(pdir, t_end_s), len(lines)))
    return lines


def _steps_at(steps, x):
    """The value of a step function [(x, v)] (sorted by x) at x: the last step at or before x, else the first."""
    v = steps[0][1]
    for sx, sv in steps:
        if sx <= x:
            v = sv
    return v


# Design: abstraction/benchmark_runner/result_plotter/design.md#capacitybound
def capacity_bound(pdir, t_end_s):
    """[(x_s, min(1, capacity / offered))] as a step function, or None (not a sleep workload, or values missing)."""
    params = _read_json(os.path.join(pdir, "params.json")) or {}
    s_args = dict((k, v) for k, v in params.get("server_args") or [])
    g_args = dict((k, v) for k, v in params.get("loadgen_args") or [])
    if s_args.get("workload") not in ("sleep", "sleep_constant") or not s_args.get("n_worker_threads"):
        return None  # cpu_burn / message_buffer: cores, not workers, limit
    workers = float(s_args["n_worker_threads"])
    start = origin(pdir, "loadgen.summary.json")
    scen = {}
    for sc in params.get("scenarios") or []:
        if not isinstance(sc, dict):
            continue  # an instance without a ServiceScenario (null)
        try:
            j = json.loads(sc.get("service_scenario") or "")
            scen[int(j["stream"])] = j
        except (ValueError, KeyError, TypeError):
            continue
    caps = []
    for k in range(params.get("server_instances") or 1):
        path = os.path.join(pdir, f"server_{k}.scenario.csv")
        if k in scen and os.path.exists(path) and start:  # ScenarioAssignment: capacity per ScenarioState
            states = scen[k].get("states") or {}

            def rate(name):
                st = states.get(name) or {}
                return 0.0 if st.get("stall") else workers * 1e6 / float(st["service_us"])
            steps = []
            with open(path, encoding="utf-8", errors="replace") as f:
                for r in csv.DictReader(f):
                    try:
                        steps.append(((int(r["unix_ns"]) - start) / 1e9, rate(r["state"])))
                    except (KeyError, ValueError, TypeError):
                        break
            if not steps:
                return None
            caps.append(steps)
        elif s_args.get("response_rate"):
            base = workers * float(s_args["response_rate"])
            fr = params.get("freeze") or {}
            if fr.get("instance") == k and fr.get("freeze_after_ms"):  # WorkerFreeze, from the load generator's start
                caps.append([(0.0, base), (fr["freeze_after_ms"] / 1000, 0.0)])
            else:
                caps.append([(0.0, base)])
        else:
            return None
    if g_args.get("rate_schedule"):  # RateSchedule
        offered = [(float(a), float(b)) for a, b in (item.split(":") for item in g_args["rate_schedule"].split(","))]
    elif g_args.get("global_rate"):
        offered = [(0.0, float(g_args["global_rate"]))]
    else:
        return None
    xs = {0.0} | {min(max(x, 0.0), t_end_s) for steps in caps + [offered] for x, _ in steps}
    return [(x, min(1.0, sum(_steps_at(c, x) for c in caps) / _steps_at(offered, x))) for x in sorted(xs)]


# Design: abstraction/benchmark_runner/result_plotter/design.md#availabilityplot
def draw_availability(output_dir, done, swept_keys):
    path = os.path.join(output_dir, "plots", "availability.html")
    lines = availability_lines(output_dir, done, swept_keys)
    if not lines:
        if os.path.exists(path):
            os.remove(path)
        return
    fig = new_figure([f"availability per {AVAILABILITY_WINDOW_MS} ms of send time (ok within slo_ms of send / finished)"])
    for label, s, _, _, color in lines:
        add_line(fig, 1, (p[0] for p in s), (p[1] for p in s), label, "lines+markers", True,
                 color=palette_color(color))
    fig.update_traces(marker=dict(size=3), line=dict(width=1))
    import plotly.graph_objects as go
    for label, s, _, bound, color in lines:  # CapacityBound: dashed steps in the point's color
        if bound:
            xs = [b[0] for b in bound] + [s[-1][0] + AVAILABILITY_WINDOW_MS / 2000]
            ys = [b[1] for b in bound] + [bound[-1][1]]
            fig.add_trace(go.Scatter(x=xs, y=ys, mode="lines", name=f"{label} capacity bound", legendgroup=label,
                                     line=dict(color=palette_color(color), dash="dash", width=1.5, shape="hv"),
                                     hovertemplate=HOVER), row=1, col=1)
    for label, _, gc, _, color in lines:
        if gc:
            add_gc_overlay(fig, 1, gc, label, palette_color(color), [0, 1])
    fig.update_xaxes(title_text="time since the load generator's run start (s)")
    fig.update_yaxes(title_text="availability", range=[0, 1.02])
    fig.update_layout(title_text="availability", showlegend=len(lines) > 1 or any(b for _, _, _, b, _ in lines))
    save_page(fig, path)


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
START_SLACK_BIN_MS = 100


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
def read_start_slacks(path):
    """[(send_ns, start_slack_ns)] of a Requests CSV ([] without the slack column), skipping
    StallWindowRequests and empty cells; None if the file is missing."""
    if not os.path.exists(path):
        return None
    samples = []
    with open(path, encoding="utf-8", errors="replace") as f:
        header = f.readline().rstrip("\n").split(",")
        if "start_slack_ns" not in header or "send_ns" not in header:
            return []  # a run made before the ExecReport
        i_slack, i_send = header.index("start_slack_ns"), header.index("send_ns")
        i_stall = header.index("in_stall_window") if "in_stall_window" in header else None
        for line in f:
            parts = line.rstrip("\n").split(",")
            if len(parts) != len(header):
                break  # e.g. a truncated last line
            if i_stall is not None and parts[i_stall] == "1":
                continue  # StallWindowRequest
            if not parts[i_slack]:
                continue
            try:
                samples.append((int(parts[i_send]), int(parts[i_slack])))
            except ValueError:
                break
    return samples


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
def start_slack_histogram(slacks):
    """[(bin centre s, fraction)] for every 100 ms bin (floor division) from the smallest to the
    largest non-empty one; empty bins in between are 0. slacks is not empty."""
    w = START_SLACK_BIN_MS * 1_000_000
    counts = {}
    for v in slacks:
        counts[v // w] = counts.get(v // w, 0) + 1  # Python // floors: -1 // w == -1
    n = len(slacks)
    return [((b + 0.5) * START_SLACK_BIN_MS / 1000, counts.get(b, 0) / n)
            for b in range(min(counts), max(counts) + 1)]


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
def failure_time_ms(params):
    """The FailureTime: params.json freeze.freeze_after_ms, else a freeze_after_ms in server_args, else None."""
    freeze = params.get("freeze")
    if freeze and freeze.get("freeze_after_ms") is not None:
        return freeze["freeze_after_ms"]
    return dict((k, v) for k, v in params.get("server_args") or []).get("freeze_after_ms")


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
def split_histograms(samples, failure_ms, histogram=None):
    """(all, before, after) histograms; before/after are None without a FailureTime or without samples.
    histogram defaults to start_slack_histogram (the EstimateErrorCdf passes estimate_error_cdf)."""
    histogram = histogram or start_slack_histogram
    hist = lambda vs: histogram(vs) if vs else None
    everything = histogram([v for _, v in samples])
    if failure_ms is None:
        return everything, None, None
    f = failure_ms * 1_000_000
    return (everything, hist([v for t, v in samples if t < f]), hist([v for t, v in samples if t >= f]))


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
def start_slack_lines(output_dir, done, swept_keys):
    """[(label, (all, before, after), color index)] for the done points with StartSlack samples."""
    lines = []
    for row in sorted(done, key=lambda r: int(r["point"])):
        pdir = os.path.join(output_dir, "points", f"point_{int(row['point']):04d}")
        samples = read_start_slacks(os.path.join(pdir, "loadgen.requests.csv"))
        if not samples:
            continue
        params = _read_json(os.path.join(pdir, "params.json")) or {}
        label = ", ".join(f"{k}={_cell(row[k])}" for k in swept_keys) or f"point {row['point']}"
        lines.append((label, split_histograms(samples, failure_time_ms(params)), len(lines)))
    return lines


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
def draw_start_slack(output_dir, done, swept_keys):
    draw_split_histograms(os.path.join(output_dir, "plots", "start_slack.html"),
                          start_slack_lines(output_dir, done, swept_keys),
                          [f"all requests (per {START_SLACK_BIN_MS} ms bin)", "sent before the failure",
                           "sent after the failure"], "deadline",
                          "start slack: RequestDeadline - worker pick-up (s)", "fraction of requests", "start_slack")


# Design: abstraction/benchmark_runner/result_plotter/design.md#startslackhistogram
# Design: abstraction/benchmark_runner/result_plotter/design.md#estimateerrorcdf
def draw_split_histograms(path, lines, titles, vline_text, x_label, y_label, page_title, step=False):
    """One page of all / before / after distributions, one line per point (shared by the StartSlackHistogram and,
    with step=True for a step CDF without markers, the EstimateErrorCdf); deleted when there is nothing to draw."""
    if not lines:
        if os.path.exists(path):
            os.remove(path)
        return
    split = any(h[1] is not None or h[2] is not None for _, h, _ in lines)
    titles = titles if split else titles[:1]
    fig = new_figure(titles)
    for col in range(1, len(titles) + 1):
        for label, hists, color in lines:
            h = hists[col - 1]
            if h is None:
                continue
            # one legend group per point: its entry (shown in the first subplot it appears in) toggles every subplot
            first = all(hists[c] is None for c in range(col - 1))
            add_line(fig, col, (p[0] for p in h), (p[1] for p in h), label, "lines" if step else "lines+markers",
                     first, color=palette_color(color))
            if step:
                fig.data[-1].line.shape = "hv"  # horizontal then vertical: y at x is the fraction <= x
        fig.add_vline(x=0, line_dash="dash", line_color="gray", annotation_text=vline_text, row=1, col=col)
    fig.update_traces(marker=dict(size=3), line=dict(width=1))
    fig.update_xaxes(title_text=x_label)
    fig.update_yaxes(title_text=y_label, rangemode="tozero", row=1, col=1)
    fig.update_yaxes(rangemode="tozero")
    if step:
        fig.update_yaxes(range=[0, 1.02])
    fig.update_layout(title_text=page_title, showlegend=len(lines) > 1)
    save_page(fig, path)


# Design: abstraction/benchmark_runner/result_plotter/design.md#estimateerrorcdf
def read_estimate_errors(path):
    """[(pick_ns, err)] of the ok forwards with an EstimatedFinish, err = (latency - estimate) / latency;
    [] for a forwards.csv without estimate_ns; None if the file is missing."""
    if not os.path.exists(path):
        return None
    out = []
    with open(path, encoding="utf-8", errors="replace") as f:
        header = f.readline().rstrip("\n").split(",")
        if "estimate_ns" not in header:
            return []  # a run made before the EstimatedFinish
        col = {c: header.index(c) for c in ("t_ns", "outcome", "latency_ns", "estimate_ns")}
        for line in f:
            parts = line.rstrip("\n").split(",")
            if len(parts) != len(header):
                break  # a truncated last line
            if parts[col["outcome"]] != "ok" or not parts[col["estimate_ns"]]:
                continue
            try:
                lat, t, est = int(parts[col["latency_ns"]]), int(parts[col["t_ns"]]), float(parts[col["estimate_ns"]])
            except ValueError:
                break
            if lat <= 0:
                continue
            out.append((t - lat, (float(lat) - est) / float(lat)))
    return out


# Design: abstraction/benchmark_runner/result_plotter/design.md#estimateerrorcdf
def estimate_error_cdf(errs):
    """[(err, i / n)] for the sorted samples, i = 1 ..= n: the step CDF's corners. errs is not empty."""
    v = sorted(errs)
    n = len(v)
    return [(e, (i + 1) / n) for i, e in enumerate(v)]


# Design: abstraction/benchmark_runner/result_plotter/design.md#estimateerrorcdf
def estimate_error_lines(output_dir, done, swept_keys):
    """[(label, (all, before, after), color index)] for the done points with EstimateError samples."""
    lines = []
    for row in sorted(done, key=lambda r: int(r["point"])):
        pdir = os.path.join(output_dir, "points", f"point_{int(row['point']):04d}")
        samples = read_estimate_errors(os.path.join(pdir, "ingress.forwards.csv"))
        if not samples:
            continue
        params = _read_json(os.path.join(pdir, "params.json")) or {}
        label = ", ".join(f"{k}={_cell(row[k])}" for k in swept_keys) or f"point {row['point']}"
        lines.append((label, split_histograms(samples, failure_time_ms(params), estimate_error_cdf), len(lines)))
    return lines


# Design: abstraction/benchmark_runner/result_plotter/design.md#estimateerrorcdf
def draw_estimate_error(output_dir, done, swept_keys):
    draw_split_histograms(os.path.join(output_dir, "plots", "estimate_error.html"),
                          estimate_error_lines(output_dir, done, swept_keys),
                          ["all ok forwards", "picked before the failure", "picked after the failure"], "exact",
                          "(latency - (queue + 1) x EwmaExecTime / k) / latency",
                          "fraction of ok forwards with err <= x", "estimate_error", step=True)


# Design: abstraction/benchmark_runner/result_plotter/design.md#expectedwaitplot
EXPECTED_WAIT_BIN_MS = 200
PICK_HEADER = "t_ns,server_id,outstanding,ewma_exec_ns"


# Design: abstraction/benchmark_runner/result_plotter/design.md#expectedwaitplot
def read_pick_log(path):
    """PickLog rows [(t_ns, server_id, outstanding, ewma_ns or None)], [] for an unknown header,
    None if the file is missing; stops at the first malformed (e.g. truncated) line."""
    if not os.path.exists(path):
        return None
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        if not f.readline().startswith(PICK_HEADER):
            return []
        for line in f:
            parts = line.rstrip("\n").split(",")
            if len(parts) < 4:
                break
            try:
                t, s, o = int(parts[0]), int(parts[1]), int(parts[2])
                e = float(parts[3]) if parts[3] else None
            except ValueError:
                break
            rows.append((t, s, o, e))
    return rows


# Design: abstraction/benchmark_runner/result_plotter/design.md#expectedwaitplot
def expected_wait_series(rows, server):
    """[(window centre s, mean (outstanding + 1) * EwmaExecTime in s)] for one backend, windows in order."""
    w = EXPECTED_WAIT_BIN_MS * 1_000_000
    bins = {}
    for t, s, o, e in rows:
        if s != server or e is None:
            continue
        b = bins.setdefault(t // w, [0.0, 0])
        b[0] += (o + 1) * e / 1e9
        b[1] += 1
    return [((b + 0.5) * EXPECTED_WAIT_BIN_MS / 1000, bins[b][0] / bins[b][1]) for b in sorted(bins)]


# Design: abstraction/benchmark_runner/result_plotter/design.md#expectedwaitplot
def expected_wait_lines(output_dir, done, swept_keys):
    """[(label, {server_id: series}, color index, slo_s or None)] for the done points with a PickLog."""
    lines = []
    for row in sorted(done, key=lambda r: int(r["point"])):
        pdir = os.path.join(output_dir, "points", f"point_{int(row['point']):04d}")
        rows = read_pick_log(os.path.join(pdir, "ingress.picks.csv"))
        if not rows:
            continue
        per_server = {s: expected_wait_series(rows, s) for s in sorted({r[1] for r in rows})}
        per_server = {s: v for s, v in per_server.items() if v}
        if not per_server:
            continue
        params = _read_json(os.path.join(pdir, "params.json")) or {}
        slo_ms = dict((k, v) for k, v in params.get("loadgen_args") or []).get("slo_ms")
        label = ", ".join(f"{k}={_cell(row[k])}" for k in swept_keys) or f"point {row['point']}"
        lines.append((label, per_server, len(lines), slo_ms / 1000 if slo_ms is not None else None))
    return lines


# Design: abstraction/benchmark_runner/result_plotter/design.md#expectedwaitplot
def draw_expected_wait(output_dir, done, swept_keys):
    path = os.path.join(output_dir, "plots", "expected_wait.html")
    lines = expected_wait_lines(output_dir, done, swept_keys)
    if not lines:
        if os.path.exists(path):
            os.remove(path)
        return
    servers = sorted({s for _, per_server, _, _ in lines for s in per_server})
    fig = new_figure([f"server {s}" for s in servers])
    for col, s in enumerate(servers, start=1):
        for label, per_server, color, _ in lines:
            if s not in per_server:
                continue
            # one legend entry per point, shown in the first subplot it appears in
            first = all(t not in per_server for t in servers[:col - 1])
            add_line(fig, col, (p[0] for p in per_server[s]), (p[1] for p in per_server[s]), label,
                     "lines+markers", first, color=palette_color(color))
        for slo in sorted({l[3] for l in lines if l[3] is not None}):
            fig.add_hline(y=slo, line_dash="dash", line_color="gray", annotation_text=f"SLO {slo:g} s", row=1, col=col)
    fig.update_traces(marker=dict(size=3), line=dict(width=1))
    fig.update_xaxes(title_text="time since the Ingress's run start (s)")
    fig.update_yaxes(title_text="(outstanding + 1) × EwmaExecTime (s)", rangemode="tozero", row=1, col=1)
    fig.update_yaxes(rangemode="tozero")
    fig.update_layout(title_text="expected_wait", showlegend=len(lines) > 1)
    save_page(fig, path)

