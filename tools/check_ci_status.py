"""Fail closed unless GitHub records every required job as actually passed."""
import json
import sys

REQUIRED_JOBS = frozenset({
    'windows-engine (windows-msvc)', 'windows-engine (windows-clang)',
    'Windows ARM64 engine (windows-msvc-arm64)',
    'Windows ARM64 engine (windows-clang-arm64)',
    'linux-engine (linux-gcc)', 'linux-engine (linux-clang)',
    'linux-engine (linux-gcc-asan)', 'Linux parser fuzz corpus (Clang)',
    'Linux Vulkan offscreen renderer', 'Linux ARM64 core (GCC)',
    'musl-engine', 'Android ARM64 core/link', 'Android native Vulkan runtime',
    'Static analysis (clang-tidy)', 'macOS core (arm64)', 'macOS core (x86_64)',
})


def verify_jobs(payload, run_id):
    jobs = payload['jobs']
    if payload['total_count'] != len(jobs):
        raise ValueError('incomplete workflow job listing')
    seen = set()
    for job in jobs:
        name = job['name']
        if job['run_id'] != run_id or name in seen:
            raise ValueError(f'wrong run or duplicate job: {name}')
        seen.add(name)
        if name in {'All checks', 'Release'}:
            continue
        if name not in REQUIRED_JOBS:
            raise ValueError(f'unexpected job: {name}')
        steps = job.get('steps') or []
        if (job['status'] != 'completed' or job['conclusion'] != 'success'
                or not any(step['conclusion'] == 'success' for step in steps)
                or any(step['status'] != 'completed' or
                       step['conclusion'] not in {'success', 'skipped'} for step in steps)):
            raise ValueError(f'job did not pass: {name} ({job["conclusion"]})')
    missing = REQUIRED_JOBS - seen
    if missing:
        raise ValueError(f'missing required jobs: {sorted(missing)}')


if __name__ == '__main__':
    with open(sys.argv[1], encoding='utf-8') as source:
        verify_jobs(json.load(source), int(sys.argv[2]))
    print(f'All {len(REQUIRED_JOBS)} required jobs passed.')
