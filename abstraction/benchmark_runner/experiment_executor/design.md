# Experiment Executor — Design

Remote paths per point: `RD = <workdir>/runs/<run_id>/point_<id, 4 digits>` on each machine. `run_id` is the last
path component of the output directory. `servers` is the list of the ServerMachines' MachineReady, in config order
([../config/design.md#servermachines](../config/design.md#servermachines)); `machines` is `servers` plus `client`,
each distinct machine once. `I = point.server_instances`, and server instance `k` (`0 ..= I-1`, the global id) runs
on `host(k) = servers[point.server_hosts[k]]`. Pid files live in each machine's workdir: `server_<k>.pid` for
instance `k` on `host(k)`, `ingress.pid` on the Ingress's machine.
`ingress_host = servers[0] if point.ingress_machine == "server" else client` is the machine that runs the Ingress
([../config/design.md#ingressplacement](../config/design.md#ingressplacement)); Config allows `server` only with one
server machine.

```
function host(k):           return servers[point.server_hosts[k]]
function local_index(k):    return number of j < k with point.server_hosts[j] == point.server_hosts[k]
```

`local_index(k)` is the instance's position on its own machine, so it listens on `listen_port + local_index(k)`.

| `server_hosts` | Instance `k` → (machine, `local_index`, port with `listen_port = 8080`) |
|---|---|
| `[0, 0]` | 0 → (0, 0, 8080); 1 → (0, 1, 8081) |
| `[0, 1]` | 0 → (0, 0, 8080); 1 → (1, 0, 8080) |
| `[0, 0, 1, 1]` | 0 → (0, 0, 8080); 1 → (0, 1, 8081); 2 → (1, 0, 8080); 3 → (1, 1, 8081) |

## run_point

```
function run_point(point, config, servers, client, run_id):
    pdir = <output_dir>/points/point_<id>
    if exists(pdir/done): return SKIPPED
    empty pdir (delete any previous partial attempt), then write pdir/params.json (the SweepPoint)
    write pdir/placement.json (see ProcessPlacement)
    reason = none
    try:
        for m in machines: run(m.transport, "mkdir -p " + quote(RD_m))
        for m in machines: stop_ingress(m, config.run.stop_timeout_s)   # leftovers, either placement
        for m in servers: stop_leftover_servers(m, config.run.stop_timeout_s)
        start_servers(point, config, servers)                            # ServerLifecycle
        start_ingress(point, config, ingress_host)                       # IngressLifecycle
        ok = client_run(point, config, client)                           # ClientRun
        if not ok: reason = "client run failed or timed out"
    except failure f: reason = f
    finally:                                                             # reverse start order
        if stop_ingress(ingress_host, config.run.stop_timeout_s) is FAILED and reason is none:
            reason = "ingress did not stop on SIGINT"
        if stop_servers(servers, point.server_hosts, config.run.stop_timeout_s) is FAILED and reason is none:
            reason = "server did not stop on SIGINT"
        collect_outputs(point, config, servers, client, ingress_host, pdir)  # always, best effort
    if reason is none: reason = validate_outputs(point, pdir)             # see Point outputs
    if reason is none: write pdir/done (empty); return DONE
    write pdir/failed containing reason; return FAILED(reason)
```

The Ingress is stopped before the servers, so its last forwards and its LoadCanceller's last `/cancel` responses
finish while the backends are still up, and every server prints its CancelCounters after all `/cancel`s it will
ever get. Leftover cleanup stops every server pid file it finds on each server machine, so a crash with more
instances than the current point is also cleaned up.

## BackgroundProgram

The servers and the Ingress share one start/stop procedure. Both print `READY_LINE` once they accept connections and
exit `0` on SIGINT after printing or writing their outputs.

```
function start_program(m, words, log, pid_file, ready_timeout_s):
    pid = start_background(m.transport, "exec " + join(quote(w) for w in words), log)
    run(m.transport, "echo " + pid + " > " + quote(pid_file))
    deadline = now + ready_timeout_s
    loop:
        if run(m.transport, "grep -q " + quote(READY_LINE) + " " + quote(log)).exit_status == 0: return
        if not alive(m.transport, pid): fail("<program> exited during startup: " + last 20 lines of log)
        if now >= deadline: fail("<program> not ready after <timeout> s")
        sleep(POLL_INTERVAL_S)

function stop_program(m, pid_file, stop_timeout_s):
    r = run(m.transport, "cat " + quote(pid_file))
    if r.exit_status != 0: return ok                                  # nothing recorded
    pid = r.stdout.strip()
    if alive(m.transport, pid):
        signal(m.transport, pid, "INT")
        wait until not alive(m.transport, pid), polling every POLL_INTERVAL_S, at most stop_timeout_s
        if still alive: signal(m.transport, pid, "KILL"); outcome = FAILED
    run(m.transport, "rm -f " + quote(pid_file))
    return outcome (ok unless KILL was needed)
```

`exec` makes the background pid the program itself, so SIGINT reaches it
([../remote_transport/design.md#background-processes](../remote_transport/design.md#background-processes)). The
placement prefix keeps this true, because `env` and `taskset` both replace themselves with the program they run
(see [ProcessPlacement](#processplacement)).

## ServerLifecycle

```
function start_servers(point, config, servers):
    for k in 0 ..= I-1:                                                   # in id order; each waits for readiness
        m = host(k)
        args  = ["--listen_addr", "0.0.0.0:" + (config.server.listen_port + local_index(k)),
                 "--queue_log_path", RD_m + "/server_" + k + ".queue.csv"]             # QueueLengthLog
                + args(point.server_args)
        if point.freeze is not none and point.freeze.instance == k:              # FreezeTarget
            args = args + ["--freeze_after_ms", format_arg(point.freeze.freeze_after_ms)]
        if point.scenarios[k] is not none:                                       # ScenarioAssignment
            args = args + ["--service_scenario", point.scenarios[k].service_scenario,
                           "--scenario_log_path", RD_m + "/server_" + k + ".scenario.csv"]   # ScenarioLog
        words = placement_prefix("server", point, m) + gc_trace_prefix(config, m)       # GcEvents
                + [m.binaries.server] + args
        start_program(m, words, RD_m + "/server_" + k + ".out",
                      <m workdir>/server_<k>.pid, config.run.server_ready_timeout_s)

function stop_servers(servers, server_hosts, stop_timeout_s):
    outcome = ok
    for k in 0 ..= len(server_hosts)-1:
        m = servers[server_hosts[k]]
        if stop_program(m, <m workdir>/server_<k>.pid, stop_timeout_s) is FAILED: outcome = FAILED
    return outcome

function stop_leftover_servers(m, stop_timeout_s):
    names = the files in <m workdir> named "server_" + decimal digits + ".pid", listed with one command
    for each name, in increasing number: stop_program(m, <m workdir>/name, stop_timeout_s)   # outcome ignored
```

Instances start in id order, so with several ServerMachines the machines take turns only in the order of the ids
(all of machine 0's, then machine 1's). Every instance's files carry its global id, on whichever machine it runs, so
the point directory looks the same with one machine or several.

Every instance always writes its QueueLengthLog
([../../server/api.md#queuelengthlog-output](../../server/api.md#queuelengthlog-output)) to its own file in the
point's remote directory; `queue_log_path` is runner-owned, so the config cannot change it.

All instances get the same program parameters, including `seed`, except for the FreezeTarget
([../config/design.md#freezetarget](../config/design.md#freezetarget)): with `point.freeze` set, only instance
`point.freeze.instance` gets `--freeze_after_ms`, after the shared arguments, so only that server's workers stop.
With two instances and `freeze = {instance: 0, freeze_after_ms: 60000}`, instance 0's arguments end in
`... --freeze_after_ms 60000` and instance 1's do not have it. Each one's per-connection ServiceTime streams
therefore start from the same seeds; the requests each receives differ, so their samples are not correlated in any
way that matters for the measurements.

The ScenarioAssignment ([../config/design.md#scenarioassignment](../config/design.md#scenarioassignment)) is the
other per-instance exception: an instance with a scenario gets `--service_scenario` (its compact JSON, one word) and
`--scenario_log_path` (its ScenarioLog, [../../server/api.md#scenariolog-output](../../server/api.md#scenariolog-output))
after the shared arguments and after `--freeze_after_ms`; an instance without one gets neither. With
`scenario_by_instance = { "0" = "stall_then_slow" }` and two instances, instance 0's arguments end in
`... --service_scenario {"states":…,"stream":0} --scenario_log_path <RD>/server_0.scenario.csv`, and instance 1's do
not have them.

## IngressLifecycle

```
function start_ingress(point, config, m):                        # m = ingress_host
    args  = ["--listen_addr", "0.0.0.0:" + config.ingress.listen_port] + args(point.ingress_args)
            + ["--output_path", RD_m + "/ingress"]
    words = placement_prefix("ingress", point, m) + [m.binaries.ingress] + args
    start_program(m, words, RD_m + "/ingress.log", <m workdir>/ingress.pid, config.run.server_ready_timeout_s)

function stop_ingress(m, stop_timeout_s):
    return stop_program(m, <m workdir>/ingress.pid, stop_timeout_s)
```

The Ingress dials no backend until the first `/ping` arrives, so it can be started before the servers are known to
be reachable from its machine; a backend it cannot reach shows up as `502`s and `bad_gateway` counts, and the load
generator's `error` outcomes. Likewise, if the client machine cannot reach an Ingress placed on the server machine,
the load generator fails to connect and the point fails.

## ClientRun

Only the load generator runs as a foreground client program. It runs in the background of one shell on the client
machine with its pid written to a file, so a timed-out run can be cleaned up. It sends to `point.loadgen_target`,
the Ingress as seen from the client machine:

```
function client_run(point, config, client):
    target = point.loadgen_target                              # 127.0.0.1:<port> or <data_addr>:<port>
    lg = placement_prefix("loadgen", point, client) +
         [client.binaries.loadgen, "--target", target] + args(point.loadgen_args) + ["--output_path", RD + "/loadgen"]
    script lines:
        cd RD || exit 97
        <lg words> > RD/loadgen.log 2>&1 &
        LP=$!; echo $LP > RD/loadgen.pid
        wait $LP; L=$?
        echo "loadgen_exit=$L"
        [ "$L" -eq 0 ]
    drain_s = 0
    if lg slo_cancel is false: drain_s = (lg drain_timeout_ms, or its default 10000) / 1000   # DrainDeadline
    timeout = lg duration_s + lg slo_ms / 1000 + drain_s + config.run.client_timeout_margin_s
    r = run(client.transport, script joined with newlines, timeout)
    if r.exit_status == -1:                                   # timed out: kill what is left
        run(client.transport, "[ -f RD/loadgen.pid ] && kill -s KILL $(cat RD/loadgen.pid); true")
    return r.exit_status == 0
```

The timeout is the load generator's own bound on its run
([../../load_generator/run_controller/design.md#drainphase](../../load_generator/run_controller/design.md#drainphase))
plus the margin: `duration_s + slo_ms / 1000` with SLOCancellation, plus `drain_timeout_ms / 1000` when
`slo_cancel = false`. A point with `duration_s = 120`, `slo_ms = 5000`, `slo_cancel = false`,
`drain_timeout_ms = 60000` and the default 60 s margin gets 120 + 5 + 60 + 60 = 245 s.

The LoadCanceller's schedule starts at the Ingress's first `/ping`, so it lines up with the load generator
without any coordination ([../../ingress/design.md#time-base](../../ingress/design.md#time-base)). Its sending phase
ends `duration_s` after that, and the Ingress is stopped only after the load generator has exited.

## ProcessPlacement

Each program starts behind a prefix of words built from its ProcessPlacement
([../config/design.md#processplacement](../config/design.md#processplacement)) and the facts its machine reported at
setup ([../remote_setup/api.md#machineready](../remote_setup/api.md#machineready)):

```
function placement_prefix(program, point, ready):          # program: "server" | "loadgen" | "ingress"
    p = point.placement[program]
    words = []
    if p.threads is not none:
        words += ["env", ready.thread_env + "=" + decimal(p.threads)]   # thread_env is set: the run flow checked it
    if p.cpu_set is not none and ready.cpu_pinning:
        words += ["taskset", "-c", p.cpu_set]
    return words                                            # empty when nothing is set

function write_placement(point, servers, client, ingress_host, pdir):
    doc = { "server":  placement_prefix("server", point, servers[0]),   # the same for every instance unless
                                                                       # the server machines differ in cpu_pinning
            "loadgen": placement_prefix("loadgen", point, client),
            "ingress": placement_prefix("ingress", point, ingress_host) }
    write pdir/placement.json = doc                         # the prefixes actually used, as word lists
```

`env` comes before `taskset`, so the thread count is set and then the CPUs are pinned. Both programs `exec` the
rest of the line. So the pid of a backgrounded or `exec`ed line is the pid of the program itself, and signals and
`wait` behave exactly as without a prefix.

| `threads` | `cpu_set` | `cpu_pinning` | Prefix (with `thread_env = GOMAXPROCS`) |
|---|---|---|---|
| none | none | any | (empty) |
| 4 | none | any | `env GOMAXPROCS=4` |
| none | `"4-7"` | true | `taskset -c 4-7` |
| 4 | `"0-3"` | true | `env GOMAXPROCS=4 taskset -c 0-3` |
| 1 | `"8"` | false | `env GOMAXPROCS=1` (pinning dropped; the run flow has already warned) |

## GcEvents

With `[server] gc_trace = true`, every server instance runs with the BuildManifest's GcTraceHook switched on, and its
GcTrace lines, which land in `server_<k>.out` with the rest of its output, are turned into **GcEvents** on the wall
clock. The run flow has already checked that the hook exists
([../design.md#run-flow](../design.md#run-flow)).

```
function gc_trace_prefix(config, m):                        # -> words; m: the instance's server machine
    if not config.server.gc_trace: return []
    return ["env"] + m.gc_trace_env                # after any ProcessPlacement prefix; env commands chain

function write_gc_events(point, k, pdir, regex):
    out = pdir/server_<k>.out
    if out does not exist: print("point <id>: server_<k>.out missing (no GcEvents)"); return
    start = none; events = []
    for each line of out, in order:
        if start is none and the line is "process_start_unix_ns " + decimal digits:
            start = that integer                                          # the server's ProcessStart line
        else if regex matches at the start of the line:
            events.append(m)
    if start is none: print("point <id>: server_<k>.out has no process_start_unix_ns line (no GcEvents)"); return
    if events is empty: print("point <id>: server_<k>.out has no GcTrace lines"); 
    write pdir/server_<k>.gc.csv:
        header "t_unix_ns,cycle,stw_start_ms,mark_ms,stw_end_ms"
        one row per event, in file order:
            t_unix_ns = start + seconds_to_ns(m.start_s), then m.cycle, m.stw_start_ms, m.mark_ms, m.stw_end_ms
            (the three durations copied exactly as written in the line)

function seconds_to_ns(s):                                  # s: decimal string "I" or "I.F"; exact, no float
    (i, f) = split s at "."; f = "" if absent
    f = (f + "000000000")[0 ..= 8]                          # keep 9 digits, truncating any further ones
    return decimal(i) * 1_000_000_000 + decimal(f)
```

- **Shared clock.** `start_s` counts from the server's process start. The ProcessStart line gives that start on
  the wall clock, so `t_unix_ns` is a wall-clock time and can be compared with the Ingress's `run_start_unix_ns`
  ([../../ingress/api.md#output_pathsummaryjson](../../ingress/api.md#output_pathsummaryjson)). Both are read on the
  same machine when the Ingress runs there; across machines (always, with several ServerMachines) the difference
  also contains their clock offset.
- **Never fails the point.** A missing start line, no GcTrace lines, or a missing `.out` file only prints one
  warning; the plots then have no GC overlay for that instance. The file is written even with no events (header
  only), so "no GC ran" and "no trace" can be told apart.
- **Exact arithmetic.** `seconds_to_ns` works on the decimal string, so `@4.507s` gives exactly `4_507_000_000` ns.

Worked example, ProcessStart `1700000000000000000`:

| Line | `start_s` | `t_unix_ns` | Check |
|---|---|---|---|
| `gc 1 @0.012s 1%: 0.018+5.1+0.042 ms clock, …` | `0.012` | 1_700_000_000_012_000_000 | + 12_000_000 |
| `gc 2 @4.507s 3%: 0.020+12+0.050 ms clock, …` | `4.507` | 1_700_000_004_507_000_000 | + 4_507_000_000 |
| `gc 3 @10s 2%: 0.01+1+0.02 ms clock, …` | `10` | 1_700_000_010_000_000_000 | no fraction |
| `listening on 0.0.0.0:8080` | — | not an event | does not match |

## Point outputs

```
function collect_outputs(point, config, servers, client, ingress_host, pdir):
    for name in [loadgen.requests.csv, loadgen.summary.json, loadgen.log]:
        fetch(client.transport, RD_client/name, pdir/name)
    for name in [ingress.cancels.csv, ingress.forwards.csv, ingress.liveness.csv, ingress.picks.csv,
                 ingress.peak_ewma_queue.csv, ingress.summary.json, ingress.log]:
        fetch(ingress_host.transport, RD_ingress_host/name, pdir/name)
    if pdir/ingress.forwards.csv does not exist:                 # ForwardLog
        print("point <id>: ingress.forwards.csv missing (left out of the forward timeline plots)")
    # ingress.liveness.csv (LivenessLog) is fetched like the others; an Ingress from before the Heartbeat Monitor
    # writes none, and its absence is not reported
    # ingress.picks.csv (PickLog) likewise: an Ingress from before the PickLog writes none; its absence is not reported
    # ingress.peak_ewma_queue.csv (the wait-queue trace, read by the InflightQueuePlot) likewise: only an Ingress with
    # a PeakEwmaDeadline wait queue writes it; its absence is not reported
    counters = []
    for k in 0 ..= I-1:
        m = host(k)
        fetch(m.transport, RD_m/server_<k>.out, pdir/server_<k>.out)
        fetch(m.transport, RD_m/server_<k>.queue.csv, pdir/server_<k>.queue.csv)          # QueueLengthLog
        if pdir/server_<k>.queue.csv does not exist:
            print("point <id>: server_<k>.queue.csv missing (left out of queue_length)")
        if point.scenarios[k] is not none:                                        # ScenarioLog
            fetch(m.transport, RD_m/server_<k>.scenario.csv, pdir/server_<k>.scenario.csv)
            if pdir/server_<k>.scenario.csv does not exist:
                print("point <id>: server_<k>.scenario.csv missing")
        if config.server.gc_trace: write_gc_events(point, k, pdir, m.gc_trace_regex)       # GcEvents
        line = last line of pdir/server_<k>.out that starts with COUNTERS_PREFIX
        if line exists:
            c = line parsed as JSON (the CancelCounters keys)
            write pdir/server_counters_<k>.json = c; counters.append(c)
    if len(counters) == I:                                   # every instance reported
        write pdir/server_counters.json = { key: sum of c.get(key, 0) over counters, for each key of COUNTER_KEYS }

COUNTER_KEYS = [cancelled_before_processing, cancelled_during_processing, completed_before_cancel,
                rejected_past_deadline]          # a key an older server does not print counts as 0

function validate_outputs(point, pdir):
    require pdir/loadgen.summary.json            else "loadgen summary missing"
    require pdir/ingress.summary.json            else "ingress summary missing"
    require pdir/server_counters.json            else "server CancelCounters line missing (instance <k>)"
    return none
```

`server_counters.json` keeps its meaning (the system's CancelCounters) by summing the instances; per-instance files
remain for inspection. The QueueLengthLog and ScenarioLog files are not required: a missing one prints one warning line and
never fails the point; the Result Plotter leaves that point out of the `queue_length` figure. The same holds for
`ingress.forwards.csv` and the forward timeline plots. Every fetch is best effort (`missing` is fine), so a failed point still keeps whatever
evidence exists.

| Instances | Counters (before, during, completed, rejected_past_deadline) | `server_counters.json` |
|---|---|---|
| 2 | (10, 1, 5, 3) and (7, 0, 4, 0) | (17, 1, 9, 3) |
| 2 | (10, 1, 5, 3) and (7, 0, 4, absent: an older server) | (17, 1, 9, 3) |
| 2 | (10, 1, 5, 3) and missing | not written; point fails |

## Design specific to Python

Shared tool `implementation/scripts/` (tooling language Python 3.11+; see `AGENTS.md` "Shared tooling"). Identical on
every `impl/<lang>` branch. Plotting needs `plotly` (`python3 -m pip install -r implementation/scripts/requirements.txt`).
Tests: `python3 -B -m unittest discover -s implementation/scripts/tests -t implementation/scripts`.

### Python choices

- `ingress.liveness.csv` is one more name in `collect_outputs`'s Ingress fetch loop; the transport's `fetch` already tolerates a missing file, and no message is printed for it. `test_ingress_outputs_from_ingress_host` checks that it is fetched when present and silent when absent.
- FreezeTarget: `start_servers` appends `["--freeze_after_ms", format_arg(point.freeze["freeze_after_ms"])]` to the words of the instance `k == point.freeze["instance"]` only. `test_freeze_target_only_on_its_instance` checks that instance 0 of two ends with it and instance 1 lacks it.
- `run_point` uses `try / except / finally`. `finally` always stops the Ingress, then the servers, and collects outputs. `KeyboardInterrupt` is recorded as reason `interrupted` and re-raised after the `failed` marker is written.
- Waiting uses `time.monotonic()` deadlines and `time.sleep(POLL_INTERVAL_S)`.
- `params.json`, `placement.json` and the `server_counters*.json` files are written with `json.dump(..., indent=2)`. `placement.json` is written right after `params.json`, before any remote command, so even a point that fails early records its placement.
- `ingress_host` is chosen once in `run_point` from `point.ingress_machine`; points read from older `params.json` files without it default to the client machine. `collect_outputs` takes the Ingress's machine and remote directory as extra arguments.
- GcEvents: `gc_trace_prefix(config, server)` adds `env` plus `MachineReady.gc_trace_env` after the ProcessPlacement prefix in `start_servers`. `collect_outputs` takes `gc_trace=` (from `BenchConfig.gc_trace`) and calls `write_gc_events`, which reads `server_<k>.out` line by line, takes the first `process_start_unix_ns` line (`re.fullmatch`) and every line the hook's regex matches with `re.match` (anchored at the start), and writes the CSV with the three durations copied as matched. `seconds_to_ns` uses `str.partition` and integer arithmetic only. Tests: `GcEventsTest` (worked example, warnings, prefix) and the server-start test.
- `collect_outputs` fetches `ingress.forwards.csv` in the same loop as the other Ingress outputs and prints the missing-file warning right after it; `tests/test_executor.py` checks the warning and the fetch.
- BackgroundProgram is `start_program(m, name, words, log, pid_file, ready_timeout_s)` and `stop_program(m, pid_file, stop_timeout_s)`; `start_servers`, `stop_servers`, `start_ingress` and `stop_ingress` are thin wrappers.
- Leftover cleanup (`stop_leftover_servers`) lists the existing `server_*.pid` files with one `ls` per server machine, as specified.
- Several ServerMachines: `run_point`, `start_servers`, `stop_servers`, `write_placement` and `collect_outputs` take the list of server `MachineReady` and, where needed, the parallel list of their remote point directories; `_as_list` also accepts a single machine (one ServerMachine), which the unit tests use. The instance-to-machine map is `point.hosts()`; `local_index(hosts, k)` gives the port offset. Tests: `test_local_index_worked_example`, `test_instances_across_server_machines`, `test_outputs_fetched_from_each_instances_machine`.
- - `placement_prefix` returns plain words. They go through the same `join` (POSIX quoting) as the rest of the command line, so `GOMAXPROCS=4` and `0-3` are passed unquoted and unchanged.
- `client_run`'s timeout: `point.arg("loadgen", "slo_cancel") is False` (the TOML boolean, so an absent parameter keeps the SLO bound) adds `drain_timeout_ms / 1000`, default 10000 ms. `ClientRunTimeoutTest` checks the worked example (245 s) and the defaults.
- ScenarioAssignment: `start_servers` appends `--service_scenario <json> --scenario_log_path <rd>/server_<k>.scenario.csv` after `--freeze_after_ms` when `point.scenarios[k]` is set (a SweepPoint without `scenarios` has none); the JSON is one word, quoted by `join`. `collect_outputs` fetches `server_<k>.scenario.csv` only for those instances and prints one warning if it is missing. Tests: `test_scenario_only_on_its_instance`, `test_scenario_log_fetched_when_assigned`.
- `COUNTER_KEYS` includes `rejected_past_deadline`; the sum uses `c.get(key, 0)`, so an older server's line without it counts 0. `test_counters_summed_over_instances` mixes a four-key and a three-key instance.

### Traceability

Generated from the `# Design:` tags in the code by `implementation/spec_tools/tracegen.py` (see `AGENTS.md`). Each link points at the first code line after the tag.
Regenerate from the repository root with `python3 implementation/spec_tools/tracegen.py --lang Python --impl implementation/scripts --ext .py --comment '#' --write`.

<!-- trace:begin -->
| Design subsection | Implementation (file:line) |
|---|---|
| [run_point](#run_point) | [executor.py:58](../../../implementation/scripts/benchrunner/executor.py#L58) |
| [BackgroundProgram](#backgroundprogram) | [executor.py:115](../../../implementation/scripts/benchrunner/executor.py#L115), [executor.py:133](../../../implementation/scripts/benchrunner/executor.py#L133) |
| [ServerLifecycle](#serverlifecycle) | [executor.py:45](../../../implementation/scripts/benchrunner/executor.py#L45), [executor.py:161](../../../implementation/scripts/benchrunner/executor.py#L161), [executor.py:173](../../../implementation/scripts/benchrunner/executor.py#L173), [executor.py:182](../../../implementation/scripts/benchrunner/executor.py#L182), [executor.py:190](../../../implementation/scripts/benchrunner/executor.py#L190), [test_executor.py:252](../../../implementation/scripts/tests/test_executor.py#L252), [test_executor.py:274](../../../implementation/scripts/tests/test_executor.py#L274), [test_executor.py:279](../../../implementation/scripts/tests/test_executor.py#L279), [test_executor.py:304](../../../implementation/scripts/tests/test_executor.py#L304), [test_executor.py:322](../../../implementation/scripts/tests/test_executor.py#L322) |
| [IngressLifecycle](#ingresslifecycle) | [executor.py:67](../../../implementation/scripts/benchrunner/executor.py#L67), [executor.py:200](../../../implementation/scripts/benchrunner/executor.py#L200), [executor.py:209](../../../implementation/scripts/benchrunner/executor.py#L209) |
| [ClientRun](#clientrun) | [executor.py:214](../../../implementation/scripts/benchrunner/executor.py#L214), [test_executor.py:59](../../../implementation/scripts/tests/test_executor.py#L59), [test_executor.py:88](../../../implementation/scripts/tests/test_executor.py#L88) |
| [ProcessPlacement](#processplacement) | [executor.py:236](../../../implementation/scripts/benchrunner/executor.py#L236), [executor.py:247](../../../implementation/scripts/benchrunner/executor.py#L247), [test_executor.py:29](../../../implementation/scripts/tests/test_executor.py#L29), [test_executor.py:39](../../../implementation/scripts/tests/test_executor.py#L39) |
| [GcEvents](#gcevents) | [executor.py:256](../../../implementation/scripts/benchrunner/executor.py#L256), [executor.py:264](../../../implementation/scripts/benchrunner/executor.py#L264), [executor.py:275](../../../implementation/scripts/benchrunner/executor.py#L275), [test_executor.py:194](../../../implementation/scripts/tests/test_executor.py#L194), [test_executor.py:202](../../../implementation/scripts/tests/test_executor.py#L202), [test_executor.py:221](../../../implementation/scripts/tests/test_executor.py#L221), [test_executor.py:241](../../../implementation/scripts/tests/test_executor.py#L241) |
| [Point outputs](#point-outputs) | [executor.py:310](../../../implementation/scripts/benchrunner/executor.py#L310), [executor.py:333](../../../implementation/scripts/benchrunner/executor.py#L333), [executor.py:365](../../../implementation/scripts/benchrunner/executor.py#L365), [test_executor.py:113](../../../implementation/scripts/tests/test_executor.py#L113), [test_executor.py:142](../../../implementation/scripts/tests/test_executor.py#L142), [test_executor.py:167](../../../implementation/scripts/tests/test_executor.py#L167), [test_executor.py:341](../../../implementation/scripts/tests/test_executor.py#L341), [test_executor.py:361](../../../implementation/scripts/tests/test_executor.py#L361) |
<!-- trace:end -->
