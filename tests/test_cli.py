import json
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
GIB = 1024**3


class ReplayTests(unittest.TestCase):
    def invoke(self, *args, trace=None):
        return subprocess.run([str(ROOT / 'disk-replay'), *args], input=trace,
                              text=True, capture_output=True, check=False)

    def example(self, *args):
        return self.invoke('--capacity', '6GiB', '--initial-used', '1GiB', '--json',
                           str(ROOT / 'examples' / 'build.tsv'), *args)

    def test_demo_compares_three_alternatives(self):
        result = self.example('--try-capacity', '8GiB', '--cleanup-before', 'package')
        self.assertEqual(result.returncode, 0, result.stderr)
        baseline, capacity, cleanup, combined = json.loads(result.stdout)
        self.assertEqual(baseline['peak'], {'step': 'package', 'time_ms': 51, 'used_bytes': 8 * GIB})
        self.assertEqual(baseline['first_over_budget'], baseline['peak'])
        self.assertIsNone(capacity['first_over_budget'])
        self.assertEqual(cleanup['peak']['used_bytes'], 6 * GIB)
        self.assertIsNone(cleanup['first_over_budget'])
        self.assertIsNone(cleanup['first_broken_use'])
        self.assertEqual(cleanup['evicted'], ['download/archive-cache'])
        self.assertEqual(cleanup['evicted_bytes'], 2 * GIB)
        self.assertEqual(cleanup['final_bytes'], baseline['final_bytes'])
        self.assertEqual(combined['capacity_bytes'], 8 * GIB)

    def test_early_cleanup_breaks_later_use(self):
        result = self.example('--cleanup-before', 'extract')
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)[1]
        self.assertIsNone(report['first_over_budget'])
        self.assertEqual(report['first_broken_use'],
                         {'id': 'download/archive-cache', 'step': 'extract', 'time_ms': 20})

    def test_initial_occupancy_can_exceed_budget(self):
        result = self.invoke('--capacity', '10', '--initial-used', '11', '--json', '-',
                             trace='0\tx\talloc\ta\t0\tkeep\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)[0]
        self.assertEqual(report['first_over_budget'], {'step': 'initial', 'time_ms': 0, 'used_bytes': 11})

    def test_equal_time_events_preserve_line_order_and_capacity_is_inclusive(self):
        trace = '1\tx\talloc\ta\t10\tcache\n1\ty\tfree\ta\t\t\n1\ty\talloc\ta\t10\tkeep\n'
        result = self.invoke('--capacity', '10', '--fail-on-over', '--json', '-', trace=trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)[0]
        self.assertEqual(report['peak']['step'], 'x')
        self.assertIsNone(report['first_over_budget'])

    def test_baseline_fails_ci_even_if_alternate_fits(self):
        result = self.example('--fail-on-over', '--cleanup-before', 'package')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIsNone(json.loads(result.stdout)[1]['first_over_budget'])

    def test_invalid_inputs_produce_no_plan(self):
        cases = {
            'use before allocation': '0\tx\tuse\ta\t\t\n',
            'allocation already live': '0\tx\talloc\ta\t1\tkeep\n0\ty\talloc\ta\t1\tkeep\n',
            'timestamps must be nondecreasing': '2\tx\talloc\ta\t1\tkeep\n1\ty\tfree\ta\t\t\n',
            'live bytes overflow': '0\tx\talloc\ta\t18446744073709551615\tkeep\n0\ty\talloc\tb\t1\tkeep\n',
            'expected six tab-separated fields': '1\tx\tfree\ta\n',
        }
        for message, trace in cases.items():
            with self.subTest(message=message):
                result = self.invoke('--capacity', '10', '--json', '-', trace=trace)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, '')
                self.assertIn(message, result.stderr)

    def test_unknown_cleanup_step_produces_no_plan(self):
        result = self.example('--cleanup-before', 'no-such-step')
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, '')
        self.assertIn('cleanup step does not occur', result.stderr)


if __name__ == '__main__':
    unittest.main()
