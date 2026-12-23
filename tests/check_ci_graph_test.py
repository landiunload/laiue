"""Invariant of build.yml: every required platform has its own job result.

This intentionally reads the repository's fixed indentation style, not general
YAML. The workflow service/linter still validates YAML and expressions.
"""

import pathlib
import re
import unittest

WORKFLOW = pathlib.Path(__file__).resolve().parents[1] / '.github/workflows/build.yml'
REQUIRED = {
    'windows-msvc-engine', 'windows-clang-engine',
    'windows-msvc-arm64-engine', 'windows-clang-arm64-engine',
    'linux-gcc-engine', 'linux-clang-engine', 'linux-gcc-asan-engine',
    'linux-fuzz-corpus', 'linux-vulkan-engine', 'linux-arm64-engine',
    'musl-engine', 'android-arm64-engine', 'android-emulator-runtime',
    'static-analysis', 'macos-arm64-engine', 'macos-x86-64-engine',
}


def verify_graph(text):
    section = text.split('\njobs:\n', 1)[1]
    starts = list(re.finditer(r'^  ([a-z0-9-]+):\s*$', section, re.M))
    jobs = {start[1]: section[start.end():starts[i + 1].start() if i + 1 < len(starts) else len(section)]
            for i, start in enumerate(starts)}
    if len(jobs) != len(starts):
        raise ValueError('duplicate job')
    gate = jobs.get('ci', '')
    deps = re.search(r'^    needs:\n((?:      - [a-z0-9-]+\n)+)', gate, re.M)
    if not deps:
        raise ValueError('missing direct dependencies')
    names = re.findall(r'^      - ([a-z0-9-]+)$', deps[1], re.M)
    if (len(names) != len(set(names)) or not REQUIRED <= set(names)
            or set(names) != jobs.keys() - {'ci', 'release'}):
        raise ValueError('incomplete direct dependencies')
    for name in names:
        if re.search(r'^    (strategy|continue-on-error):', jobs[name], re.M):
            raise ValueError(f'non-independent required job: {name}')
    if ('\n    name: All checks\n' not in gate or '\n    if: always()\n' not in gate
            or "always() && (contains(needs.*.result, 'failure') ||" not in gate
            or "contains(needs.*.result, 'cancelled') ||" not in gate
            or "contains(needs.*.result, 'skipped'))" not in gate
            or '\n        run: exit 1\n' not in gate):
        raise ValueError('incomplete status gate')
    if '\n    needs: ci\n' not in jobs.get('release', ''):
        raise ValueError('release bypasses status gate')


class CIGraphTest(unittest.TestCase):
    def setUp(self):
        self.text = WORKFLOW.read_text(encoding='utf-8')

    def test_required_jobs_are_independent(self):
        verify_graph(self.text)

    def test_missing_dependency_is_rejected(self):
        for name in REQUIRED:
            with self.subTest(name=name), self.assertRaises(ValueError):
                verify_graph(self.text.replace(f'      - {name}\n', '', 1))

    def test_matrix_or_optional_job_is_rejected(self):
        for header in ['    strategy:\n      matrix:\n        preset: [one, two]\n',
                       '    continue-on-error: true\n']:
            with self.subTest(header=header), self.assertRaises(ValueError):
                verify_graph(self.text.replace('  macos-arm64-engine:\n',
                                               '  macos-arm64-engine:\n' + header, 1))

    def test_cancellation_and_release_guards_are_required(self):
        for old, new in [("contains(needs.*.result, 'cancelled')", 'false'),
                         ('    needs: ci\n', '    needs: macos-x86-64-engine\n')]:
            with self.subTest(guard=old), self.assertRaises(ValueError):
                verify_graph(self.text.replace(old, new, 1))


if __name__ == '__main__':
    unittest.main()
