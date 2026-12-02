# Tooling language: Python 3.11+ (shared tool implementation/scripts)
# Source: abstraction/benchmark_runner/config/design.md (config v0.38.0)
"""Run from the repository root:
python3 -B -m unittest discover -s implementation/scripts/tests -t implementation/scripts"""

import os
import tempfile
import unittest

from benchrunner import config as cfg

BASE = """
[repo]
url = "file:///tmp/repo"
[machines.server]
host = "local"
[machines.client]
host = "local"
[server]
response_rate = 2000
cancel_mode = ["ignore", "cooperative"]
[load_gen]
num_clients = 4
global_rate = [1000, 2000]
slo_ms = 5
duration_s = 2
[ingress]
cancel_rate = 100
"""


class ConfigTest(unittest.TestCase):
    def load(self, text):
        with tempfile.NamedTemporaryFile("w", suffix=".toml", delete=False) as f:
            f.write(text)
        try:
            return cfg.load_config(f.name, "/runner")
        finally:
            os.unlink(f.name)

    def assertConfigError(self, text, fragment):
        with self.assertRaises(cfg.ConfigError) as cm:
            self.load(text)
        self.assertIn(fragment, str(cm.exception))

    # Design: abstraction/benchmark_runner/config/design.md#sweepexpansion
    def test_worked_example_order(self):
        points = cfg.expand_sweep(self.load(BASE))
        got = [(p.swept["server.cancel_mode"], p.swept["load_gen.global_rate"]) for p in points]
        self.assertEqual(got, [("ignore", 1000), ("ignore", 2000), ("cooperative", 1000), ("cooperative", 2000)])
        self.assertEqual([p.id for p in points], [0, 1, 2, 3])
        p = points[3]
        self.assertEqual(p.server_args, [("response_rate", 2000), ("cancel_mode", "cooperative")])
        self.assertEqual(dict(p.ingress_args), {"cancel_rate": 100, "backends": "127.0.0.1:8080", "num_clients": 4,
                                                "duration_s": 2})
        self.assertEqual(p.server_instances, 1)

    # Design: abstraction/benchmark_runner/config/design.md#sweepexpansion
    def test_sweep_order(self):
        c = self.load(BASE + '[run]\nsweep_order = ["load_gen.global_rate", "server.cancel_mode"]\n')
        points = cfg.expand_sweep(c)
        got = [(p.swept["load_gen.global_rate"], p.swept["server.cancel_mode"]) for p in points]
        self.assertEqual(got, [(1000, "ignore"), (1000, "cooperative"), (2000, "ignore"), (2000, "cooperative")])

    # Design: abstraction/benchmark_runner/config/design.md#backends
    def test_instances_and_backends(self):
        text = BASE.replace("response_rate = 2000", "response_rate = 2000\ninstances = 2\nlisten_port = 8080") \
            .replace('[machines.server]\nhost = "local"', '[machines.server]\nhost = "local"\ndata_addr = "172.31.23.63"')
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertEqual(dict(p.ingress_args)["backends"], "172.31.23.63:8080,172.31.23.63:8081")
        self.assertEqual(p.server_instances, 2)
        self.assertEqual(p.to_json()["server_instances"], 2)
        self.assertNotIn("instances", dict(p.server_args))
        self.assertConfigError(BASE.replace("response_rate = 2000", "instances = 0"), "server.instances must be")
        self.assertConfigError(BASE.replace("response_rate = 2000", "instances = [1, 2]"), "cannot be swept")
        self.assertConfigError(BASE.replace("response_rate = 2000", "listen_port = 65535\ninstances = 2"), "<= 65535")
        self.assertConfigError(BASE.replace("[ingress]", "[canceller]"), "unknown table [canceller]")
        self.assertConfigError(BASE.replace("cancel_rate = 100", "backends = \"x:1\""), "set by the runner")

    # Design: abstraction/benchmark_runner/config/design.md#ingressplacement
    def test_ingress_placement(self):
        srv = BASE.replace("response_rate = 2000", "response_rate = 2000\ninstances = 2") \
            .replace('[machines.server]\nhost = "local"', '[machines.server]\nhost = "local"\ndata_addr = "172.31.23.63"')
        p = cfg.expand_sweep(self.load(srv))[0]
        self.assertEqual((p.ingress_machine, p.loadgen_target), ("client", "127.0.0.1:9090"))
        p = cfg.expand_sweep(self.load(srv.replace("[ingress]", '[ingress]\nmachine = "server"')))[0]
        self.assertEqual((p.ingress_machine, p.loadgen_target), ("server", "172.31.23.63:9090"))
        self.assertEqual(dict(p.ingress_args)["backends"], "127.0.0.1:8080,127.0.0.1:8081")
        self.assertEqual(p.to_json()["ingress_machine"], "server")
        self.assertConfigError(srv.replace("[ingress]", '[ingress]\nmachine = "both"'), 'must be "client" or "server"')
        self.assertConfigError(srv.replace("[ingress]", '[ingress]\nmachine = "server"\nlisten_port = 8081'),
                               "collides with a server instance port")
        self.load(srv.replace("[ingress]", '[ingress]\nlisten_port = 8081'))  # no collision across machines

    def test_no_sweep_is_one_point(self):
        text = BASE.replace('["ignore", "cooperative"]', '"ignore"').replace("[1000, 2000]", "1000")
        points = cfg.expand_sweep(self.load(text))
        self.assertEqual(len(points), 1)
        self.assertEqual(points[0].swept, {})

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_validation_errors(self):
        self.assertConfigError(BASE + "[server2]\n", "unknown table")
        self.assertConfigError(BASE.replace("response_rate", "listen_addr"), "set by the runner")
        self.assertConfigError(BASE.replace("num_clients = 4", 'num_clients = 4').replace(
            "response_rate = 2000", 'response_rate = 2000\nqueue_log_path = "x.csv"'), "server.queue_log_path is set by the runner")
        swept = cfg.expand_sweep(self.load(BASE.replace("response_rate = 2000",
                                                        "response_rate = 2000\nqueue_sample_interval_ms = [5, 50]")))
        self.assertEqual(sorted({dict(p.server_args)["queue_sample_interval_ms"] for p in swept}), [5, 50])
        self.assertConfigError(BASE.replace("global_rate", "global_load"), "unknown key load_gen.global_load")
        self.assertConfigError(BASE.replace("response_rate = 2000", "listen_port = [1, 2]"), "cannot be swept")
        self.assertConfigError(BASE.replace("slo_ms = 5", ""), "load_gen.slo_ms is required")
        self.assertConfigError(BASE.replace("global_rate = [1000, 2000]", "global_rate = []"), "non-empty array")
        self.assertConfigError(BASE + '[run]\nsweep_order = ["server.cancel_mode"]\n', "exactly once")
        self.assertConfigError(BASE.replace('host = "local"\n[machines.client]', 'host = "h"\nuser = ""\n[machines.client]', 1),
                               "machines.server.user must be a non-empty string")
        self.assertConfigError(BASE.replace('host = "local"\n[machines.client]', 'host = "h"\nssh_port = 0\n[machines.client]', 1),
                               "ssh_port must be an integer")

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_ssh_config_alias_machines(self):
        from unittest import mock
        text = BASE.replace('[machines.server]\nhost = "local"', '[machines.server]\nhost = "metafail-exp-1"') \
            .replace('[machines.client]\nhost = "local"', '[machines.client]\nhost = "metafail-exp-2"')
        with mock.patch.object(cfg.transport, "ssh_hostname", return_value="18.144.18.190") as resolve:
            c = self.load(text)
        resolve.assert_called_once_with("metafail-exp-1")
        s = c.machines["server"][0]
        self.assertEqual((s.user, s.ssh_key, s.ssh_port, s.data_addr), (None, None, None, "18.144.18.190"))
        with mock.patch.object(cfg.transport, "ssh_hostname") as resolve:
            c = self.load(text.replace('host = "metafail-exp-1"', 'host = "metafail-exp-1"\ndata_addr = "172.31.23.63"'))
        resolve.assert_not_called()
        self.assertEqual(c.machines["server"][0].data_addr, "172.31.23.63")

    # Design: abstraction/benchmark_runner/config/design.md#servermachines
    def test_server_machines(self):
        two = BASE.replace('[machines.server]\nhost = "local"',
                           '[[machines.server]]\nhost = "a"\ndata_addr = "172.31.30.174"\n'
                           '[[machines.server]]\nhost = "b"\ndata_addr = "172.31.21.15"')
        c = self.load(two)
        self.assertEqual([m.host for m in c.machines["server"]], ["a", "b"])
        p = cfg.expand_sweep(c)[0]
        self.assertEqual((p.server_instances, p.server_hosts), (2, [0, 1]))
        self.assertEqual(p.arg("ingress", "backends"), "172.31.30.174:8080,172.31.21.15:8080")
        self.assertEqual(p.to_json()["server_hosts"], [0, 1])
        self.assertEqual(p.loadgen_target, "127.0.0.1:9090")
        # worked example: two tables, two instances each
        p = cfg.expand_sweep(self.load(two.replace("response_rate = 2000", "response_rate = 2000\ninstances = 2")))[0]
        self.assertEqual((p.server_instances, p.server_hosts), (4, [0, 0, 1, 1]))
        self.assertEqual(p.arg("ingress", "backends"),
                         "172.31.30.174:8080,172.31.30.174:8081,172.31.21.15:8080,172.31.21.15:8081")
        # one table: unchanged
        p = cfg.expand_sweep(self.load(BASE.replace("response_rate = 2000", "response_rate = 2000\ninstances = 2")))[0]
        self.assertEqual((p.server_instances, p.server_hosts), (2, [0, 0]))
        self.assertEqual(p.arg("ingress", "backends"), "127.0.0.1:8080,127.0.0.1:8081")

    # Design: abstraction/benchmark_runner/config/design.md#servermachines
    def test_server_machines_errors(self):
        tables = lambda n: "".join(f'[[machines.server]]\nhost = "h{i}"\ndata_addr = "10.0.0.{i}"\n' for i in range(n))
        base = BASE.replace('[machines.server]\nhost = "local"\n', "")
        msg = "machines.server must be a table or an array of 1..=16 tables"
        self.assertConfigError(base.replace("[machines.client]", "[machines]\nserver = []\n[machines.client]"), msg)
        self.assertConfigError(base.replace("[machines.client]", tables(17) + "[machines.client]"), msg)
        self.assertConfigError(base.replace("[machines.client]", '[machines]\nserver = "x"\n[machines.client]'), msg)
        self.assertConfigError(base.replace("[machines.client]", tables(2) + 'user = ""\n[machines.client]'),
                               "machines.server[1].user must be a non-empty string")
        same = '[[machines.server]]\nhost = "h"\ndata_addr = "1.1.1.1"\n' * 2
        self.assertConfigError(base.replace("[machines.client]", same + "[machines.client]"),
                               "machines.server[0] and machines.server[1] are the same machine (use server.instances)")
        self.assertConfigError(base.replace("[machines.client]", tables(2) + "[machines.client]")
                               .replace("cancel_rate = 100", 'cancel_rate = 100\nmachine = "server"'),
                               'ingress.machine = "server" needs exactly one server machine')

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_heartbeat_params_pass_through(self):
        text = BASE.replace("response_rate = 2000", "response_rate = 2000\nheartbeat_interval_ms = 500") \
                   .replace("cancel_rate = 100", "cancel_rate = 100\nheartbeat_timeout_ms = 1000")
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertEqual((p.arg("server", "heartbeat_interval_ms"), p.arg("ingress", "heartbeat_timeout_ms")), (500, 1000))

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_drain_params_pass_through(self):
        text = BASE.replace("duration_s = 2", "duration_s = 2\nslo_cancel = false\ndrain_timeout_ms = 60000")
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertEqual((p.arg("loadgen", "slo_cancel"), p.arg("loadgen", "drain_timeout_ms")), (False, 60000))
        self.assertEqual(cfg.format_arg(False), "false")  # written as --slo_cancel false

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_reject_past_deadline_passes_through(self):
        p = cfg.expand_sweep(self.load(BASE.replace("response_rate = 2000", "response_rate = 2000\nreject_past_deadline = true")))[0]
        self.assertIs(p.arg("server", "reject_past_deadline"), True)
        self.assertEqual(cfg.format_arg(True), "true")  # written as --reject_past_deadline true

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_lb_retry_params_pass_through(self):
        text = BASE.replace("cancel_rate = 100", 'cancel_rate = 100\nlb_retry_policy = "timeout"\nlb_max_retries = 2\nlb_retry_timeout_ms = 2000')
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertEqual((p.arg("ingress", "lb_retry_policy"), p.arg("ingress", "lb_max_retries"),
                          p.arg("ingress", "lb_retry_timeout_ms")), ("timeout", 2, 2000))
        text = BASE.replace("cancel_rate = 100", 'cancel_rate = 100\nlb_retry_policy = "anxious"\nlb_retry_anxiety_ratio = 0.3')
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertEqual((p.arg("ingress", "lb_retry_policy"), p.arg("ingress", "lb_retry_anxiety_ratio")), ("anxious", 0.3))
        p = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100", "cancel_rate = 100\nlb_retry_late_factor = 10")))[0]
        self.assertEqual(p.arg("ingress", "lb_retry_late_factor"), 10)

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_arrival_rng_and_forward_mode_pass_through(self):
        text = BASE.replace("cancel_rate = 100", 'cancel_rate = 100\nforward_mode = "hedge"').replace(
            "duration_s = 2", 'duration_s = 2\narrival_rng = "native"')
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertEqual((p.arg("ingress", "forward_mode"), p.arg("loadgen", "arrival_rng")), ("hedge", "native"))
        p = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100", "cancel_rate = 100\nlb_filter_margin = [1.1, 2.0]")))
        self.assertEqual(sorted({x.arg("ingress", "lb_filter_margin") for x in p}), [1.1, 2.0])  # sweepable
        p = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100", "cancel_rate = 100\nlb_probe_tau_ms = 4000")))[0]
        self.assertEqual(p.arg("ingress", "lb_probe_tau_ms"), 4000)
        tb = "\n".join(f"{k} = {v}" for k, v in [("lb_tb_slo_ms", 4000), ("lb_tb_init_rate", "[50, 100]"),
                        ("lb_tb_max_tokens", 10), ("lb_tb_mult_dec", 2), ("lb_tb_add_inc_limit", 2),
                        ("lb_tb_add_inc_frac", 0.1), ("lb_tb_min_rate_frac", 0.1)])
        p = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100", "cancel_rate = 100\n" + tb)))
        self.assertEqual(sorted({x.arg("ingress", "lb_tb_init_rate") for x in p}), [50, 100])  # TokenBucketFilter, sweepable
        self.assertEqual([p[0].arg("ingress", k) for k in ("lb_tb_slo_ms", "lb_tb_min_rate_frac")], [4000, 0.1])
        p = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100", "cancel_rate = 100\nlb_bbr_init_cwnd = [10, 20]")))
        self.assertEqual(sorted({x.arg("ingress", "lb_bbr_init_cwnd") for x in p}), [10, 20])  # BbrFilter, sweepable
        p = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100", "cancel_rate = 100\nlb_hopeless_drop = true")))[0]
        self.assertEqual(p.arg("ingress", "lb_hopeless_drop"), True)  # HopelessDrop switch passes through
        p = cfg.expand_sweep(self.load(BASE.replace("duration_s = 2", 'duration_s = 2\nrate_schedule = "0:200,30:120"')))[0]
        self.assertEqual(p.arg("loadgen", "rate_schedule"), "0:200,30:120")  # RateSchedule passes through

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_lb_filter_passes_through(self):
        p = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100", 'cancel_rate = 100\nlb_filter = "deadline"')))[0]
        self.assertEqual(p.arg("ingress", "lb_filter"), "deadline")

    # Design: abstraction/benchmark_runner/config/design.md#freezetarget
    def test_freeze_target(self):
        two = BASE.replace('[machines.server]\nhost = "local"\n',
                           '[[machines.server]]\nhost = "h0"\ndata_addr = "10.0.0.0"\n'
                           '[[machines.server]]\nhost = "h1"\ndata_addr = "10.0.0.1"\n')
        # neither: no freeze
        p = cfg.expand_sweep(self.load(two))[0]
        self.assertIsNone(p.freeze)
        self.assertIsNone(p.to_json()["freeze"])
        # freeze_after_ms alone: an ordinary parameter of every instance
        p = cfg.expand_sweep(self.load(two.replace("response_rate = 2000", "response_rate = 2000\nfreeze_after_ms = 60000")))[0]
        self.assertEqual((p.arg("server", "freeze_after_ms"), p.freeze), (60000, None))
        # with freeze_instance: only in SweepPoint.freeze
        text = two.replace("response_rate = 2000", "response_rate = 2000\nfreeze_after_ms = 60000\nfreeze_instance = 0")
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertIsNone(p.arg("server", "freeze_after_ms"))
        self.assertEqual(p.freeze, {"instance": 0, "freeze_after_ms": 60000})
        self.assertEqual(p.to_json()["freeze"], {"instance": 0, "freeze_after_ms": 60000})
        # swept freeze_after_ms
        text = two.replace("response_rate = 2000",
                           "response_rate = 2000\nfreeze_after_ms = [30000, 60000]\nfreeze_instance = 1")
        got = [p.freeze for p in cfg.expand_sweep(self.load(text))]
        self.assertIn({"instance": 1, "freeze_after_ms": 30000}, got)
        self.assertIn({"instance": 1, "freeze_after_ms": 60000}, got)
        # errors
        self.assertConfigError(two.replace("response_rate = 2000", "freeze_after_ms = 1\nfreeze_instance = 2"),
                               "server.freeze_instance must be an integer in 0..=1")
        self.assertConfigError(two.replace("response_rate = 2000", "freeze_after_ms = 1\nfreeze_instance = -1"),
                               "server.freeze_instance must be an integer in 0..=1")
        self.assertConfigError(two.replace("response_rate = 2000", "freeze_instance = 0"),
                               "server.freeze_instance needs server.freeze_after_ms")
        self.assertConfigError(two.replace("response_rate = 2000", "freeze_after_ms = 1\nfreeze_instance = [0, 1]"),
                               "server.freeze_instance cannot be swept")

    # Design: abstraction/benchmark_runner/config/design.md#scenarioassignment
    def test_scenario_assignment(self):
        scen = """
[scenarios.stall_then_slow]
states = { fast = { service_us = 400000 }, down = { stall = true }, slow = { service_us = 800000 } }
schedule = [[0, "fast"], [60000, "down"], [80000, "slow"]]

[scenarios.flap]
states = { fast = { service_us = 400000 }, down = { stall = true } }
markov = { initial = "fast", step_ms = 1000, p = { fast = { fast = 0.95, down = 0.05 }, down = { down = 0.7, fast = 0.3 } } }
"""
        two = (BASE.replace('[machines.server]\nhost = "local"\n',
                            '[[machines.server]]\nhost = "h0"\ndata_addr = "10.0.0.0"\n'
                            '[[machines.server]]\nhost = "h1"\ndata_addr = "10.0.0.1"\n')
               .replace("response_rate = 2000", 'response_rate = 2.5\nworkload = "sleep_constant"') + scen)
        stall = ('{"states":{"fast":{"service_us":400000},"down":{"stall":true},"slow":{"service_us":800000}},'
                 '"schedule":[[0,"fast"],[60000,"down"],[80000,"slow"]],"stream":0}')
        flap = ('{"states":{"fast":{"service_us":400000},"down":{"stall":true}},"markov":{"initial":"fast",'
                '"step_ms":1000,"p":{"fast":{"fast":0.95,"down":0.05},"down":{"down":0.7,"fast":0.3}}},"stream":%d}')

        def scenarios(server_keys):
            text = two.replace('workload = "sleep_constant"', 'workload = "sleep_constant"\n' + server_keys)
            points = cfg.expand_sweep(self.load(text))
            self.assertTrue(all(p.scenarios == points[0].scenarios for p in points))  # the same every point
            self.assertEqual(points[0].to_json()["scenarios"], points[0].scenarios)
            return points[0].scenarios

        self.assertEqual(scenarios(""), [None, None])
        self.assertEqual(scenarios('scenario_by_instance = { "0" = "stall_then_slow" }'),
                         [{"name": "stall_then_slow", "service_scenario": stall}, None])
        self.assertEqual(scenarios('scenario = "flap"'),
                         [{"name": "flap", "service_scenario": flap % 0}, {"name": "flap", "service_scenario": flap % 1}])
        self.assertEqual(scenarios('scenario = "flap"\nscenario_by_instance = { 0 = "stall_then_slow" }'),
                         [{"name": "stall_then_slow", "service_scenario": stall},
                          {"name": "flap", "service_scenario": flap % 1}])
        p = cfg.expand_sweep(self.load(two.replace('workload = "sleep_constant"',
                                                   'workload = "sleep_constant"\nscenario = "flap"')))[0]
        self.assertEqual(p.arg("server", "response_rate"), 2.5)  # other parameters go to every instance
        # errors
        bad = lambda keys, extra="": two.replace('workload = "sleep_constant"', 'workload = "sleep_constant"\n' + keys) + extra
        self.assertConfigError(bad('scenario_by_instance = { "2" = "flap" }'),
                               "server.scenario_by_instance: instance 2 must be in 0..=1")
        self.assertConfigError(bad('scenario_by_instance = { "01" = "flap" }'),
                               "server.scenario_by_instance: instance 01 must be in 0..=1")
        self.assertConfigError(bad('scenario_by_instance = { "0" = "nope" }'),
                               "server.scenario_by_instance: nope must name a [scenarios] table")
        self.assertConfigError(bad('scenario = "nope"'), "server.scenario must name a [scenarios] table")
        self.assertConfigError(bad('scenario = ["flap", "stall_then_slow"]'), "server.scenario cannot be swept")
        self.assertConfigError(bad('scenario_by_instance = "flap"'),
                               'server.scenario_by_instance must be a table of "<instance>" = "<scenario>"')
        self.assertConfigError(two.replace('workload = "sleep_constant"', 'workload = "sleep"\nscenario = "flap"'),
                               'server.scenario needs server.workload = "sleep_constant"')
        self.assertConfigError(two.replace('workload = "sleep_constant"', 'workload = ["sleep_constant", "sleep"]\nscenario = "flap"'),
                               'server.scenario needs server.workload = "sleep_constant"')
        self.assertConfigError(bad("", '[scenarios.x]\nstates = {}\nschedule = []\nstream = 3\n'),
                               "scenarios.x.stream is set by the runner")
        self.assertConfigError(bad("", '[scenarios.x]\nstates = {}\nschedule = []\nmarkov = {}\n'),
                               "scenarios.x needs exactly one of schedule and markov")
        self.assertConfigError(bad("", '[scenarios.x]\nschedule = []\n'), "scenarios.x.states is required")
        self.assertConfigError(bad("", '[scenarios.x]\nstates = {}\nschedule = []\nother = 1\n'),
                               "unknown key scenarios.x.other")
        self.assertConfigError(bad("", '[scenarios.x]\nstates = { a = { at = 1979-05-27 } }\nschedule = []\n'),
                               "scenarios.x may hold only tables, arrays, strings, numbers and booleans")
        self.assertConfigError(bad("", '[scenarios.x]\nstates = { a = { p = inf } }\nschedule = []\n'),
                               "scenarios.x may hold only tables, arrays, strings, numbers and booleans")
        self.assertConfigError(bad('service_scenario = "{}"'), "server.service_scenario is set by the runner")
        self.assertConfigError(bad('scenario_log_path = "x"'), "server.scenario_log_path is set by the runner")
        # a [scenarios] table that no instance uses is allowed
        self.assertEqual(cfg.expand_sweep(self.load(two))[0].scenarios, [None, None])

    def test_defaults(self):
        c = self.load(BASE)
        self.assertEqual(c.listen_port, 8080)
        self.assertEqual(c.machines["server"][0].data_addr, "127.0.0.1")
        self.assertEqual(c.machines["client"].workdir, "~/cancellation-bench")
        self.assertTrue(c.run.output_dir.startswith("/runner/results/"))
        self.assertEqual((c.run.cooldown_s, c.run.on_failure), (2.0, "continue"))

    # Design: abstraction/benchmark_runner/config/design.md#argument-formatting
    def test_format_arg(self):
        self.assertEqual([cfg.format_arg(v) for v in (True, 8, 0.5, 2000.0, "ignore")],
                         ["true", "8", "0.5", "2000.0", "ignore"])

    # Design: abstraction/benchmark_runner/config/design.md#cancelratefraction
    def test_cancel_rate_fraction_worked_example(self):
        text = BASE.replace("[1000, 2000]", "[10, 700]").replace('["ignore", "cooperative"]', '"ignore"') \
            .replace("cancel_rate = 100", "cancel_rate_fraction = [0.01, 0.75]")
        points = cfg.expand_sweep(self.load(text))
        got = [(p.swept["load_gen.global_rate"], p.swept["ingress.cancel_rate_fraction"],
                cfg.format_arg(dict(p.ingress_args)["cancel_rate"])) for p in points]
        self.assertEqual(got, [(10, 0.01, "0.1"), (10, 0.75, "7.5"), (700, 0.01, "7.0"), (700, 0.75, "525.0")])
        self.assertEqual([k for k, _ in points[0].ingress_args], ["backends", "num_clients", "duration_s", "cancel_rate"])
        self.assertNotIn("cancel_rate_fraction", dict(points[0].ingress_args))
        for rate, frac, want in [(3, 0.1, "0.30000000000000004"), (1000, 1.0, "1000.0"), (10, 2.5, "25.0")]:
            self.assertEqual(cfg.format_arg(cfg.derived_cancel_rate(rate, frac)), want)

    # Design: abstraction/benchmark_runner/config/design.md#cancelratefraction
    def test_cancel_rate_fraction_sweep_order_and_errors(self):
        text = BASE.replace("cancel_rate = 100", "cancel_rate_fraction = [0.1, 0.2]")
        c = self.load(text + '[run]\nsweep_order = ["load_gen.global_rate", "ingress.cancel_rate_fraction", '
                             '"server.cancel_mode"]\n')
        self.assertEqual(len(cfg.expand_sweep(c)), 8)
        self.assertEqual(self.load(text).swept_keys(),
                         ["server.cancel_mode", "load_gen.global_rate", "ingress.cancel_rate_fraction"])
        self.assertConfigError(BASE.replace("cancel_rate = 100", "cancel_rate = 1\ncancel_rate_fraction = 0.1"),
                               "not both")
        self.assertConfigError(BASE.replace("cancel_rate = 100", "cancel_rate_fraction = 0"), "number > 0")
        self.assertConfigError(BASE.replace("cancel_rate = 100", "cancel_rate_fraction = []"), "non-empty array")
        self.assertConfigError(BASE.replace("global_rate = [1000, 2000]", "")
                               .replace("cancel_rate = 100", "cancel_rate_fraction = 0.1"), "global_rate is required")

    # Design: abstraction/benchmark_runner/config/design.md#linkedsweep
    def test_linked_sweep_worked_example(self):
        text = (BASE.replace('["ignore", "cooperative"]', '"ignore"').replace("[1000, 2000]", "[60, 70]")
                .replace("duration_s = 2", "duration_s = 2\nretry_timeout_ms = [183.258, 240.795]\nmax_retries = [0, 1]")
                + '[run]\nlink = { "load_gen.retry_timeout_ms" = "load_gen.global_rate" }\n')
        c = self.load(text)
        self.assertEqual(c.swept_keys(), ["load_gen.global_rate", "load_gen.max_retries"])
        points = cfg.expand_sweep(c)
        got = [(p.swept["load_gen.global_rate"], p.swept["load_gen.max_retries"],
                p.linked["load_gen.retry_timeout_ms"]) for p in points]
        self.assertEqual(got, [(60, 0, 183.258), (60, 1, 183.258), (70, 0, 240.795), (70, 1, 240.795)])
        self.assertNotIn("load_gen.retry_timeout_ms", points[0].swept)
        self.assertEqual([k for k, _ in points[3].loadgen_args],
                         ["num_clients", "global_rate", "slo_ms", "duration_s", "retry_timeout_ms", "max_retries"])
        self.assertEqual(dict(points[3].loadgen_args)["retry_timeout_ms"], 240.795)
        self.assertEqual(points[3].to_json()["linked"], {"load_gen.retry_timeout_ms": 240.795})
        self.assertEqual(cfg.expand_sweep(self.load(BASE))[0].to_json()["linked"], {})
        # duplicate driver values pair by index
        dup = text.replace("[60, 70]", "[60, 60]").replace("[183.258, 240.795]", "[100, 200]") \
            .replace("max_retries = [0, 1]", "max_retries = 1")
        self.assertEqual([p.linked["load_gen.retry_timeout_ms"] for p in cfg.expand_sweep(self.load(dup))], [100, 200])

    # Design: abstraction/benchmark_runner/config/design.md#linkedsweep
    def test_linked_sweep_errors(self):
        text = (BASE.replace('["ignore", "cooperative"]', '"ignore"')
                .replace("duration_s = 2", "duration_s = 2\nretry_timeout_ms = [150, 300]"))
        link = '[run]\nlink = { "load_gen.retry_timeout_ms" = "load_gen.global_rate" }\n'
        self.assertConfigError(text.replace("[150, 300]", "150") + link,
                               "run.link: load_gen.retry_timeout_ms must be an array program parameter")
        self.assertConfigError(text.replace("[1000, 2000]", "100") + link,
                               "run.link: driver load_gen.global_rate of load_gen.retry_timeout_ms must be a swept key")
        self.assertConfigError(text.replace("[150, 300]", "[150, 300, 450]") + link,
                               "must have the same number of values")
        self.assertConfigError(text + link.replace("\n", '\nsweep_order = ["load_gen.global_rate", '
                                                   '"load_gen.retry_timeout_ms"]\n', 1),
                               "run.sweep_order must list every swept key exactly once")
        self.assertConfigError(text + '[run]\nlink = { "load_gen.retry_timeout_ms" = 5 }\n',
                               'run.link must map "<section>.<param>" keys')
        self.assertEqual(len(cfg.expand_sweep(self.load(text + "[run]\nlink = {}\n"))), 4)  # plain cross product

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_lb_policy_is_an_ingress_param(self):
        points = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100",
                                                         'cancel_rate = 100\nlb_policy = ["round_robin", "power_of_two"]')))
        self.assertEqual(len(points), 8)
        self.assertEqual([dict(p.ingress_args)["lb_policy"] for p in points[:2]], ["round_robin", "power_of_two"])
        self.assertConfigError(BASE.replace("cancel_rate = 100", "incr_rand_max = 4"), "unknown key ingress.incr_rand_max")

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_gc_trace(self):
        self.assertFalse(self.load(BASE).gc_trace)
        c = self.load(BASE.replace("[server]", "[server]\ngc_trace = true", 1))
        self.assertTrue(c.gc_trace)
        self.assertNotIn("gc_trace", dict(cfg.expand_sweep(c)[0].server_args))  # runner-owned, never passed on
        for bad in ('"yes"', "1", "[true, false]"):
            self.assertConfigError(BASE.replace("[server]", f"[server]\ngc_trace = {bad}", 1),
                                   "server.gc_trace must be true or false")

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_server_workload_params(self):
        points = cfg.expand_sweep(self.load(BASE.replace("[server]",
            '[server]\nworkload = "message_buffer"\nwindow_size = 1000\nn_gc_binary_tree_size = 64\n'
            'n_messages_per_request = [10, 50]', 1)))
        self.assertEqual(len(points), 8)
        args = [dict(p.server_args) for p in points]
        self.assertEqual(sorted({a["n_messages_per_request"] for a in args}), [10, 50])
        self.assertEqual((args[0]["workload"], args[0]["window_size"], args[0]["n_gc_binary_tree_size"]),
                         ("message_buffer", 1000, 64))
        self.assertConfigError(BASE.replace("[server]", "[server]\nmessage_bytes = 1024", 1),
                               "unknown key server.message_bytes")

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_ewma_beta_is_an_ingress_param(self):
        points = cfg.expand_sweep(self.load(BASE.replace("cancel_rate = 100",
                                                         'cancel_rate = 100\nlb_policy = "ewma"\newma_beta = [0.5, 0.9]')))
        self.assertEqual(len(points), 8)
        self.assertEqual([dict(p.ingress_args)["ewma_beta"] for p in points[:2]], [0.5, 0.9])
        self.assertEqual(dict(points[0].ingress_args)["lb_policy"], "ewma")

    # Design: abstraction/benchmark_runner/config/design.md#processplacement
    def test_process_placement(self):
        text = BASE.replace("response_rate = 2000", 'response_rate = 2000\nthreads = 4\ncpu_set = "0-3"')
        p = cfg.expand_sweep(self.load(text))[0]
        self.assertEqual(p.placement, {"server": {"threads": 4, "cpu_set": "0-3"},
                                       "loadgen": {"threads": None, "cpu_set": None},
                                       "ingress": {"threads": None, "cpu_set": None}})
        self.assertNotIn("threads", dict(p.server_args))
        self.assertEqual(p.to_json()["placement"]["server"]["cpu_set"], "0-3")
        none = cfg.expand_sweep(self.load(BASE))[0].placement
        self.assertTrue(all(v is None for prog in none.values() for v in prog.values()))
        self.assertConfigError(BASE.replace("num_clients = 4", "num_clients = 4\nthreads = 0"), "integer >= 1")
        self.assertConfigError(BASE.replace("num_clients = 4", "num_clients = 4\nthreads = [1, 2]"), "cannot be swept")
        self.assertConfigError(BASE.replace("num_clients = 4", 'num_clients = 4\ncpu_set = "0-"'), "CPU list")
        self.assertEqual(self.load(BASE.replace("num_clients = 4", 'num_clients = 4\ncpu_set = "0,2,4-5"'))
                         .placement["load_gen"]["cpu_set"], "0,2,4-5")

    # Design: abstraction/benchmark_runner/config/design.md#processplacement
    def test_n_worker_threads_is_a_program_param(self):
        text = BASE.replace("response_rate = 2000", "response_rate = 2000\nn_worker_threads = [1, 4]\nthreads = 8")
        points = cfg.expand_sweep(self.load(text))
        self.assertEqual(len(points), 8)  # 2 cancel_mode x 2 n_worker_threads x 2 global_rate
        self.assertEqual(sorted({dict(p.server_args)["n_worker_threads"] for p in points}), [1, 4])
        self.assertTrue(all(p.placement["server"] == {"threads": 8, "cpu_set": None} for p in points))
        only_threads = cfg.expand_sweep(self.load(BASE.replace("response_rate = 2000", "response_rate = 2000\nthreads = 2")))[0]
        self.assertNotIn("n_worker_threads", dict(only_threads.server_args))

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_initial_stall_ms_per_program(self):
        text = BASE.replace("response_rate = 2000", "response_rate = 2000\ninitial_stall_ms = [0, 2000]").replace(
            "cancel_rate = 100", "cancel_rate = 100\ninitial_stall_ms = 500")
        points = cfg.expand_sweep(self.load(text))
        self.assertEqual(sorted({dict(p.server_args)["initial_stall_ms"] for p in points}), [0, 2000])
        self.assertTrue(all(dict(p.ingress_args)["initial_stall_ms"] == 500 for p in points))
        unset = cfg.expand_sweep(self.load(BASE))[0]
        self.assertNotIn("initial_stall_ms", dict(unset.server_args))  # program default (1000) applies

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_n_waiting_requests_is_a_load_gen_param(self):
        text = BASE.replace("num_clients = 4", "num_clients = 4\nn_waiting_requests = [1, 100]")
        points = cfg.expand_sweep(self.load(text))
        self.assertEqual(sorted({dict(p.loadgen_args)["n_waiting_requests"] for p in points}), [1, 100])
        self.assertNotIn("n_waiting_requests", dict(cfg.expand_sweep(self.load(BASE))[0].loadgen_args))

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_queue_discipline_is_a_server_param(self):
        text = BASE.replace("[server]\n", '[server]\nqueue_discipline = ["fifo", "edf"]\n', 1)
        points = cfg.expand_sweep(self.load(text))
        self.assertEqual({dict(p.server_args)["queue_discipline"] for p in points}, {"fifo", "edf"})
        self.assertNotIn("queue_discipline", dict(cfg.expand_sweep(self.load(BASE))[0].server_args))

    # Design: abstraction/benchmark_runner/config/design.md#sweepexpansion
    def test_initial_stall_copied_to_load_gen(self):
        def stall(text):
            return {dict(p.loadgen_args).get("initial_stall_ms") for p in cfg.expand_sweep(self.load(text))}
        self.assertEqual(stall(BASE), {None})                                       # neither: defaults apply
        server_only = BASE.replace("[server]\n", "[server]\ninitial_stall_ms = 500\n", 1)
        self.assertEqual(stall(server_only), {500})
        swept = BASE.replace("[server]\n", "[server]\ninitial_stall_ms = [0, 1000]\n", 1)
        self.assertEqual(stall(swept), {0, 1000})
        for p in cfg.expand_sweep(self.load(swept)):                                # per point
            self.assertEqual(dict(p.loadgen_args)["initial_stall_ms"], dict(p.server_args)["initial_stall_ms"])
        both = server_only.replace("num_clients = 4", "num_clients = 4\ninitial_stall_ms = 200")
        self.assertEqual(stall(both), {200})                                        # load_gen wins

    # Design: abstraction/benchmark_runner/config/design.md#benchconfig
    def test_retry_parameters_are_load_gen_params(self):
        text = BASE.replace("num_clients = 4", "num_clients = 4\nretry_timeout_ms = 150\nmax_retries = [0, 1]")
        points = cfg.expand_sweep(self.load(text))
        self.assertEqual(sorted({dict(p.loadgen_args)["max_retries"] for p in points}), [0, 1])
        self.assertEqual({dict(p.loadgen_args)["retry_timeout_ms"] for p in points}, {150})
        args = dict(cfg.expand_sweep(self.load(BASE))[0].loadgen_args)
        self.assertNotIn("retry_timeout_ms", args)  # program defaults apply
        self.assertNotIn("max_retries", args)

    # Design: abstraction/benchmark_runner/config/design.md#oracleargs
    def test_oracle_args(self):
        two = (BASE.replace('[machines.server]\nhost = "local"\n',
                            '[[machines.server]]\nhost = "h0"\ndata_addr = "10.0.0.0"\n'
                            '[[machines.server]]\nhost = "h1"\ndata_addr = "10.0.0.1"\n')
               .replace("response_rate = 2000", 'response_rate = 2.5\nworkload = "sleep_constant"\nseed = 7\n'
                        'n_worker_threads = 10')
               .replace("cancel_rate = 100", 'lb_policy = "peak_ewma"\nlb_filter = "oracle"')
               + '[scenarios.fast]\nstates = { fast = { service_us = 400000 } }\nschedule = [[0, "fast"]]\n')
        fast = '{"states":{"fast":{"service_us":400000}},"schedule":[[0,"fast"]],"stream":%d}'
        p = cfg.expand_sweep(self.load(two.replace('n_worker_threads = 10', 'n_worker_threads = 10\nscenario = "fast"')))[0]
        args = dict(p.ingress_args)
        self.assertEqual(args["lb_oracle_scenarios"], "[" + fast % 0 + "," + fast % 1 + "]")
        self.assertEqual(args["lb_oracle_seed"], 7)
        self.assertEqual(args["lb_oracle_workers"], "10,10")
        self.assertEqual([k for k, _ in p.ingress_args][-3:], ["lb_oracle_scenarios", "lb_oracle_seed", "lb_oracle_workers"])
        with self.assertRaises(cfg.ConfigError) as cm:
            cfg.expand_sweep(self.load(two.replace('n_worker_threads = 10',
                                                   'n_worker_threads = 10\nscenario_by_instance = { "0" = "fast" }')))
        self.assertIn("ingress.lb_filter oracle needs a scenario on every server instance", str(cm.exception))
        self.assertConfigError(two.replace('lb_filter = "oracle"', 'lb_filter = "oracle"\nlb_oracle_seed = 1'),
                               "lb_oracle_seed")


if __name__ == "__main__":
    unittest.main()
