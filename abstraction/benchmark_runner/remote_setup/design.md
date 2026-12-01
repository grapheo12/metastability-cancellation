# Remote Setup — Design

## SourcePin

Runs on the operator machine, in the operator's repository.

```
function source_pin(repo_url):
    branch = current branch name                                # detached HEAD -> PinError
    if branch starts with "impl/": lang = branch without "impl/"
    else if branch starts with "validation/" and the rest contains "-":                 # ValidationBranch
        lang = the rest up to its first "-"                     # validation/envoy-god -> envoy
    else: PinError("check out an impl/<lang> branch")
    if any tracked file is modified or staged: PinError("commit your changes first")   # untracked files are ignored
    commit = full HEAD commit id
    remote = commit id of refs/heads/<branch> at repo_url (ls-remote)
    if remote is missing: PinError("push <branch> to <repo_url> first")
    if remote != commit:  PinError("<repo_url> has <remote> for <branch>, local HEAD is <commit>; push or pull first")
    manifest = read_manifest(implementation/<lang>/benchmark_manifest.toml from the working tree)
    if manifest.lang != lang: PinError("manifest lang mismatch")
    return SourcePin(repo_url, branch, lang, commit, manifest)
```

A **ValidationBranch** `validation/<lang>-<name>` is a fork of `impl/<lang>` that carries an experiment of its own
(for example `validation/envoy-god`, the OracleFilter). It is pinned like `impl/<lang>`: the same BuildManifest, the
same machines' build, at its own branch and commit.

| Branch | Pinned language | Check |
|---|---|---|
| `impl/envoy` | `envoy` | |
| `validation/envoy-god` | `envoy` | up to the first `-` |
| `validation/go` | — | PinError: no `-` |
| `main` | — | PinError |

Reading the manifest from the operator's working tree is safe, because the tree is clean and at `commit`, so the
file is the same one the machines will check out.

## BuildManifest

```
function read_manifest(path):
    doc = parse_toml(path)                       # PinError if missing or malformed
    require the keys lang, required_tools, build, binaries.{server, loadgen, ingress} (exactly these three binaries)
    allow the optional keys thread_env, gc_trace_env, gc_trace_regex; any other key is a PinError
    if thread_env is present: require a non-empty string of letters, digits and "_" not starting with a digit
    if gc_trace_env or gc_trace_regex is present: require both                         # GcTraceHook
        gc_trace_env: a non-empty array of "NAME=value" strings, NAME as for thread_env, value without whitespace
        gc_trace_regex: compiles, and has the named groups cycle, start_s, stw_start_ms, mark_ms, stw_end_ms
    require required_tools to be an array of non-empty strings without whitespace
    require the binaries to be relative paths without ".."
    return BuildManifest          # thread_env, gc_trace_env, gc_trace_regex = none when absent
```

The two `gc_trace_*` keys are the **GcTraceHook**: how to switch on a runtime's per-cycle garbage-collection trace
(the GcTrace) and how to read one of its lines. A language without a collector, or without such a trace, leaves them
out. The Experiment Executor uses them when a config sets `[server] gc_trace`.

The manifest is the language hook of the [Shared tooling](../../../AGENTS.md#shared-tooling) rules. Each
`impl/<lang>` branch provides one, and the runner never assumes anything else about a language.

## Machine setup

```
function setup_machine(t, role, machine, pin, timeout_s):
    workdir  = resolve "~" in machine.workdir with home(t)
    repo_dir = workdir + "/repo"
    check(t, "command -v git", "git is not installed on <role>")
    if run(t, "test -d " + quote(repo_dir + "/.git")).exit_status == 0:
        check(t, "git -C <repo_dir> fetch --quiet <repo_url> <branch>", timeout_s)
    else:
        check(t, "mkdir -p <workdir> && git clone --quiet <repo_url> <repo_dir>", timeout_s)
        check(t, "git -C <repo_dir> fetch --quiet <repo_url> <branch>", timeout_s)
    check(t, "git -C <repo_dir> checkout --quiet --force --detach <commit>")
    require stdout of "git -C <repo_dir> rev-parse HEAD" == commit
    for tool in pin.manifest.required_tools:
        check(t, "command -v <tool>", "<tool> is not installed on <role> (the runner does not install tools)")
    impl_dir = repo_dir + "/implementation/" + pin.lang
    check(t, "cd <impl_dir> && " + pin.manifest.build, timeout_s)     # the build string is used verbatim
    for program in [server, loadgen, ingress]:
        path = impl_dir + "/" + manifest.binaries[program]
        check(t, "test -x " + quote(path), "<program> binary missing after build on <role>")
    cpu_pinning = (run(t, "command -v taskset").exit_status == 0)    # absent is not an error
    return MachineReady(t, role, workdir, repo_dir, binaries, machine.data_addr if role == "server",
                        pin.manifest.thread_env, pin.manifest.gc_trace_env, pin.manifest.gc_trace_regex,
                        cpu_pinning)

function check(t, command, message_or_timeout):
    r = run(t, command, timeout)                  # default timeout 120 s
    if r.exit_status != 0: SetupError("<role>: <message>: <last 20 lines of stderr>")
```

Every word except the manifest's `build` string is passed through `quote`
([../remote_transport/design.md#command-quoting](../remote_transport/design.md#command-quoting)). The `build`
string is a shell command by contract.

Both machines are set up in parallel, and the run continues only if both succeed. If both machines are the same
host with the same `workdir` (e.g. two `local` machines), the two setups would race on one clone. So setup runs
**once** for that pair, and both MachineReady values share the result.

## Design specific to Python

Shared tool `implementation/scripts/` (tooling language Python 3.11+; see `AGENTS.md` "Shared tooling"). Identical on
every `impl/<lang>` branch. Plotting needs `plotly` (`python3 -m pip install -r implementation/scripts/requirements.txt`).
Tests: `python3 -B -m unittest discover -s implementation/scripts/tests -t implementation/scripts`.

### Python choices

- The operator-side git queries (`symbolic-ref`, `status --porcelain --untracked-files=no`, `rev-parse`, `ls-remote`) run through `subprocess.run(["git", "-C", repo_root, ...])`.
- The manifest is parsed with `tomllib`. Its errors are `PinError`, because they are found while pinning.
- `thread_env` is checked with the regular expression `[A-Za-z_][A-Za-z0-9_]*` (`re.fullmatch`). `BuildManifest.thread_env`, `MachineReady.thread_env` and `MachineReady.cpu_pinning` are dataclass fields with defaults `None`, `None`, `False`. In the same-machine case the client's MachineReady copies both from the server's.
- GcTraceHook: `_gc_trace_hook` checks the two keys together. `gc_trace_env` words are `NAME=value` with `NAME` matching the same pattern as `thread_env` and no whitespace. `gc_trace_regex` must compile with `re` and have the named groups in `GC_TRACE_GROUPS`. Both become optional dataclass fields (default `None`) of `BuildManifest` and `MachineReady`, passed by keyword. `test_gc_trace_hook` also runs the regex of `implementation/go/benchmark_manifest.toml` on a real gctrace line, when that file exists.
- The two machines are set up in parallel with `concurrent.futures.ThreadPoolExecutor(max_workers=2)`. The same-machine case is detected by equal `(host, user, ssh_port, workdir)`, and then setup runs once.

### Traceability

Generated from the `# Design:` tags in the code by `implementation/spec_tools/tracegen.py` (see `AGENTS.md`). Each link points at the first code line after the tag.
Regenerate from the repository root with `python3 implementation/spec_tools/tracegen.py --lang Python --impl implementation/scripts --ext .py --comment '#' --write`.

<!-- trace:begin -->
| Design subsection | Implementation (file:line) |
|---|---|
| [SourcePin](#sourcepin) | [remote_setup.py:77](../../../implementation/scripts/benchrunner/remote_setup.py#L77), [remote_setup.py:88](../../../implementation/scripts/benchrunner/remote_setup.py#L88), [test_remote_setup.py:32](../../../implementation/scripts/tests/test_remote_setup.py#L32) |
| [BuildManifest](#buildmanifest) | [remote_setup.py:37](../../../implementation/scripts/benchrunner/remote_setup.py#L37), [remote_setup.py:113](../../../implementation/scripts/benchrunner/remote_setup.py#L113), [remote_setup.py:144](../../../implementation/scripts/benchrunner/remote_setup.py#L144), [test_remote_setup.py:39](../../../implementation/scripts/tests/test_remote_setup.py#L39), [test_remote_setup.py:54](../../../implementation/scripts/tests/test_remote_setup.py#L54), [test_remote_setup.py:81](../../../implementation/scripts/tests/test_remote_setup.py#L81) |
| [Machine setup](#machine-setup) | [remote_setup.py:170](../../../implementation/scripts/benchrunner/remote_setup.py#L170), [remote_setup.py:208](../../../implementation/scripts/benchrunner/remote_setup.py#L208), [test_remote_setup.py:107](../../../implementation/scripts/tests/test_remote_setup.py#L107) |
<!-- trace:end -->
