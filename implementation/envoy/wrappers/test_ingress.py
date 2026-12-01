# Source: abstraction/ingress/design.md (ingress v0.23.0)
# Source: abstraction/ingress/load_balancer/design.md (load_balancer v0.31.0)
"""Tests of the impl/envoy Ingress wrapper (bin/ingress.py): validation and the generated Envoy config."""
import io
import os
import sys
import unittest
from contextlib import redirect_stderr

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "bin"))
import ingress  # noqa: E402

BASE = ["--backends", "10.0.0.1:8080,10.0.0.2:8080", "--num_clients", "4", "--lb_policy", "peak_ewma",
        "--forward_mode", "hedge"]


def error_of(argv):
    """The validation error printed for argv (exit status 2), or None if it validates."""
    err = io.StringIO()
    try:
        with redirect_stderr(err):
            ingress.parse(argv)
    except SystemExit as e:
        assert e.code == 2, e.code
        return err.getvalue().strip()
    return None


class TokenBucketFlags(unittest.TestCase):
    # Design: abstraction/ingress/design.md#configuration-validation
    def test_validation(self):
        self.assertIsNone(error_of(BASE + ["--lb_filter", "token_bucket", "--lb_tb_slo_ms", "4000"]))
        self.assertEqual(error_of(BASE + ["--lb_filter", "token_bucket"]),
                         "lb_tb_slo_ms is required with lb_filter token_bucket")
        self.assertEqual(error_of(BASE[:4] + ["--lb_policy", "ewma", "--lb_filter", "token_bucket"]),
                         "lb_filter token_bucket needs lb_policy peak_ewma")
        for flag, bad, msg in [("--lb_tb_init_rate", "0", "lb_tb_init_rate must be a finite number > 0"),
                               ("--lb_tb_max_tokens", "0.5", "lb_tb_max_tokens must be a finite number >= 1"),
                               ("--lb_tb_mult_dec", "1", "lb_tb_mult_dec must be a finite number > 1"),
                               ("--lb_tb_add_inc_limit", "nan", "lb_tb_add_inc_limit must be a finite number >= 1"),
                               ("--lb_tb_add_inc_frac", "-1", "lb_tb_add_inc_frac must be a finite number >= 0"),
                               ("--lb_tb_min_rate_frac", "1.5", "lb_tb_min_rate_frac must be a number in (0, 1]"),
                               ("--lb_tb_slo_ms", "inf", "lb_tb_slo_ms must be a finite number > 0")]:
            self.assertEqual(error_of(BASE + [flag, bad]), msg, flag)  # validated even without token_bucket

    # Design: abstraction/ingress/load_balancer/design.md#tokenbucketfilter
    def test_envoy_config(self):
        args = ingress.parse(BASE + ["--lb_filter", "token_bucket", "--lb_tb_slo_ms", "4000", "--lb_tb_init_rate",
                                     "100", "--lb_retry_policy", "anxious", "--lb_max_retries", "1"])
        cluster = ingress.envoy_config(args, args.backends.split(","), 9901, "/dev/null")["static_resources"][
            "clusters"][0]
        tc = cluster["load_balancing_policy"]["policies"][0]["typed_extension_config"]["typed_config"]
        self.assertEqual(tc["token_bucket"], {"slo": "4.000000s", "init_rate": 100.0, "max_tokens": 10.0,
                                              "mult_dec": 2.0, "add_inc_limit": 2.0, "add_inc_frac": 0.1,
                                              "min_rate_frac": 0.1})
        names = [f["name"] for f in cluster["typed_extension_protocol_options"][
            "envoy.extensions.upstreams.http.v3.HttpProtocolOptions"]["http_filters"]]
        self.assertEqual(names, ["envoy.filters.http.testbed_token_bucket", "envoy.filters.http.testbed_anxious",
                                 "envoy.filters.http.upstream_codec"])
        plain = ingress.parse(BASE + ["--lb_filter", "deadline_provisional_rtt"])
        c2 = ingress.envoy_config(plain, plain.backends.split(","), 9901, "/dev/null")["static_resources"]["clusters"][0]
        self.assertNotIn("token_bucket", c2["load_balancing_policy"]["policies"][0]["typed_extension_config"][
            "typed_config"])
        self.assertNotIn("http_filters", c2["typed_extension_protocol_options"][
            "envoy.extensions.upstreams.http.v3.HttpProtocolOptions"])


class BbrFlags(unittest.TestCase):
    # Design: abstraction/ingress/design.md#configuration-validation
    def test_validation(self):
        self.assertIsNone(error_of(BASE + ["--lb_filter", "bbr"]))
        self.assertEqual(ingress.parse(BASE + ["--lb_filter", "bbr"]).lb_bbr_init_cwnd, 10)
        self.assertEqual(error_of(BASE[:4] + ["--lb_policy", "ewma", "--lb_filter", "bbr"]),
                         "lb_filter bbr needs lb_policy peak_ewma")
        for bad in ["3", "0", "-1", "4.5", "x", "4294967296"]:  # validated even without bbr
            self.assertEqual(error_of(BASE + ["--lb_bbr_init_cwnd", bad]), "lb_bbr_init_cwnd must be an integer >= 4",
                             bad)
        self.assertIsNone(error_of(BASE + ["--lb_bbr_init_cwnd", "4"]))

    # Design: abstraction/ingress/load_balancer/design.md#bbrfilter
    def test_envoy_config(self):
        args = ingress.parse(BASE + ["--lb_filter", "bbr", "--lb_bbr_init_cwnd", "20", "--lb_retry_policy", "anxious",
                                     "--lb_max_retries", "1"])
        cluster = ingress.envoy_config(args, args.backends.split(","), 9901, "/dev/null")["static_resources"][
            "clusters"][0]
        tc = cluster["load_balancing_policy"]["policies"][0]["typed_extension_config"]["typed_config"]
        self.assertEqual(tc["bbr"], {"init_cwnd": 20})
        self.assertNotIn("token_bucket", tc)
        names = [f["name"] for f in cluster["typed_extension_protocol_options"][
            "envoy.extensions.upstreams.http.v3.HttpProtocolOptions"]["http_filters"]]
        self.assertEqual(names, ["envoy.filters.http.testbed_bbr", "envoy.filters.http.testbed_anxious",
                                 "envoy.filters.http.upstream_codec"])


class HopelessDropFlag(unittest.TestCase):
    # Design: abstraction/ingress/design.md#configuration-validation
    def test_validation(self):
        self.assertFalse(ingress.parse(BASE + ["--lb_filter", "deadline_provisional_rtt"]).lb_hopeless_drop)
        self.assertEqual(error_of(BASE + ["--lb_hopeless_drop", "yes"]), "lb_hopeless_drop must be true or false")
        self.assertEqual(error_of(BASE + ["--lb_filter", "token_bucket", "--lb_tb_slo_ms", "4000",
                                          "--lb_hopeless_drop", "true"]),
                         "lb_hopeless_drop true needs lb_filter deadline_provisional_rtt, queue_rtprop, queue_rtprop_probe or bbr")
        self.assertIsNone(error_of(BASE + ["--lb_filter", "bbr", "--lb_hopeless_drop", "true"]))

    # Design: abstraction/ingress/load_balancer/design.md#hopelessdrop
    def test_envoy_config(self):
        args = ingress.parse(BASE + ["--lb_filter", "deadline_provisional_rtt", "--lb_hopeless_drop", "true"])
        cluster = ingress.envoy_config(args, args.backends.split(","), 9901, "/dev/null")["static_resources"][
            "clusters"][0]
        tc = cluster["load_balancing_policy"]["policies"][0]["typed_extension_config"]["typed_config"]
        self.assertTrue(tc["hopeless_drop"])
        self.assertNotIn("bbr", tc)
        names = [f["name"] for f in cluster["typed_extension_protocol_options"][
            "envoy.extensions.upstreams.http.v3.HttpProtocolOptions"]["http_filters"]]
        self.assertEqual(names, ["envoy.filters.http.testbed_bbr", "envoy.filters.http.upstream_codec"])
        off = ingress.parse(BASE + ["--lb_filter", "deadline_provisional_rtt"])
        c2 = ingress.envoy_config(off, off.backends.split(","), 9901, "/dev/null")["static_resources"]["clusters"][0]
        self.assertNotIn("hopeless_drop", c2["load_balancing_policy"]["policies"][0]["typed_extension_config"][
            "typed_config"])



class QueueRtpropFlag(unittest.TestCase):
    # Design: abstraction/ingress/design.md#configuration-validation
    def test_validation(self):
        self.assertIsNone(error_of(BASE + ["--lb_filter", "queue_rtprop", "--lb_hopeless_drop", "true"]))
        self.assertEqual(error_of(BASE + ["--lb_policy", "round_robin", "--lb_filter", "queue_rtprop"]),
                         "lb_filter queue_rtprop needs lb_policy peak_ewma")

    # Design: abstraction/ingress/load_balancer/design.md#queuertpropfilter
    def test_envoy_config(self):
        args = ingress.parse(BASE + ["--lb_filter", "queue_rtprop", "--lb_hopeless_drop", "true"])
        cluster = ingress.envoy_config(args, args.backends.split(","), 9901, "/dev/null")["static_resources"][
            "clusters"][0]
        tc = cluster["load_balancing_policy"]["policies"][0]["typed_extension_config"]["typed_config"]
        self.assertTrue(tc["queue_rtprop"])
        self.assertTrue(tc["hopeless_drop"])
        self.assertNotIn("bbr", tc)
        names = [f["name"] for f in cluster["typed_extension_protocol_options"][
            "envoy.extensions.upstreams.http.v3.HttpProtocolOptions"]["http_filters"]]
        self.assertEqual(names, ["envoy.filters.http.testbed_bbr", "envoy.filters.http.upstream_codec"])
        plain = ingress.parse(BASE + ["--lb_filter", "queue_rtprop"])
        c2 = ingress.envoy_config(plain, plain.backends.split(","), 9901, "/dev/null")["static_resources"]["clusters"][0]
        names2 = [f["name"] for f in c2["typed_extension_protocol_options"][
            "envoy.extensions.upstreams.http.v3.HttpProtocolOptions"]["http_filters"]]
        self.assertIn("envoy.filters.http.testbed_bbr", names2)  # the filter feeds the QueueRound without HopelessDrop
        self.assertNotIn("queue_probe", tc)


class QueueRtpropProbeFlag(unittest.TestCase):
    # Design: abstraction/ingress/design.md#configuration-validation
    def test_validation(self):
        self.assertIsNone(error_of(BASE + ["--lb_filter", "queue_rtprop_probe", "--lb_hopeless_drop", "true"]))
        self.assertEqual(error_of(BASE + ["--lb_policy", "round_robin", "--lb_filter", "queue_rtprop_probe"]),
                         "lb_filter queue_rtprop_probe needs lb_policy peak_ewma")

    # Design: abstraction/ingress/load_balancer/design.md#queueprobe
    def test_envoy_config(self):
        args = ingress.parse(BASE + ["--lb_filter", "queue_rtprop_probe"])
        cluster = ingress.envoy_config(args, args.backends.split(","), 9901, "/dev/null")["static_resources"][
            "clusters"][0]
        tc = cluster["load_balancing_policy"]["policies"][0]["typed_extension_config"]["typed_config"]
        self.assertTrue(tc["queue_rtprop"])
        self.assertTrue(tc["queue_probe"])
        names = [f["name"] for f in cluster["typed_extension_protocol_options"][
            "envoy.extensions.upstreams.http.v3.HttpProtocolOptions"]["http_filters"]]
        self.assertEqual(names, ["envoy.filters.http.testbed_bbr", "envoy.filters.http.upstream_codec"])


if __name__ == "__main__":
    unittest.main()
