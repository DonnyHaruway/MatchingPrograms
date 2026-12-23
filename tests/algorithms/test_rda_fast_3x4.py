#!/usr/bin/env python3
"""The fast 3x4 evaluator must reproduce the reference engine's complete state."""

import contextlib
import io
import json
from pathlib import Path
import random
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "experiments/weak_stability"))
import run_rda_fast_3x4 as fast
import run_rda_stability_exhaustive as runner

BUILD = Path(sys.argv.pop(1)).resolve()


def reference(pairs, ranges):
    """Independent per-input evaluation by the existing driver and C++ engine."""
    domain = runner.Domain(3, 4, [1, 1, 2], pairs)
    engine = runner.Engine(BUILD / fast.REFERENCE_NAME, domain)
    try:
        for start, count in ranges:
            state = runner.initial_state(start)
            for i in range(start, start + count):
                problem = domain.problem(i)
                runner.add_result(state, problem, engine.evaluate(problem))
            yield start, count, state
    finally:
        engine.close()


class Fast3x4(unittest.TestCase):
    def test_every_pair_count_matches_reference_engine(self):
        for pairs in range(1, 7):
            rng = random.Random(20261223 + pairs)
            total = runner.Domain(3, 4, [1, 1, 2], pairs).total
            ranges = [(0, 500), (total - 500, 500)] + [(rng.randrange(total - 1000), 1000) for _ in range(8)]
            for start, count, expected in reference(pairs, ranges):
                domain, config, actual = fast.compute(pairs, start, count, 2, BUILD)
                self.assertEqual(fast.differences((config, actual), (config, expected)), [], (pairs, start))

    def test_splitting_and_thread_count_do_not_change_totals(self):
        start, count = 7_123_456_789, 3_000_001
        for pairs in (1, 3, 6):
            _, config, whole = fast.compute(pairs, start, count, 1, BUILD)
            _, _, split = fast.compute(pairs, start, count, 3, BUILD, segments=7)
            self.assertEqual(fast.differences((config, whole), (config, split)), [])

    def test_saved_run_compare_verify_and_detected_difference(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            command = lambda *args: fast.main([str(a) for a in args])
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                run = ["run", "--pairs", "2", "--count", 2000, "--jobs", 2, "--build", BUILD, "--root", root]
                self.assertEqual(command(*run), 0)
                saved = root / "fast_3x4_k2"
                self.assertEqual(command(*run), 0)  # A completed result is kept.
                (_, _, state), = reference(2, [(0, 2000)])
                _, config = fast.fast_config(2, 0, 2000, BUILD)
                domain = runner.Domain(3, 4, [1, 1, 2], 2)
                fast.save(root / "expected", domain, config, state)
                self.assertEqual(command("compare", saved, root / "expected"), 0)
                self.assertEqual((saved / "summary.csv").read_text(), (root / "expected/summary.csv").read_text())
                self.assertEqual(command("verify", root / "expected", "--build", BUILD, "--jobs", 2), 0)
                state["stats"]["nodes"] += 1
                fast.save(root / "changed", domain, config, state)
                self.assertEqual(command("compare", saved, root / "changed"), 1)
                self.assertEqual(command("verify", root / "changed", "--build", BUILD, "--jobs", 2), 1)
            self.assertFalse(json.loads((saved / "completion.json").read_text())["whole_domain_complete"])


if __name__ == "__main__":
    unittest.main()
