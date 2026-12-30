#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Summarize net-observe.sh from stdin. Print fixed labels and counters only."""
import collections
import statistics
import sys


def gap(samples, runnable):
    """Longest plateau of process ticks AND leader switches, in observed ms."""
    best = 0
    first = previous = None
    for s in samples:
        if runnable and s['state'] != 'R':
            previous = None
            continue
        key = (s['user'], s['system'], s['switches'])
        if key != previous:
            first = s['at']
        previous = key
        best = max(best, s['at'] - first)
    return best


def fields(line):
    result = {}
    for pair in line.split()[1:]:
        if '=' in pair:
            k, v = pair.split('=', 1)
            result[k] = int(v) if v.lstrip('-').isdigit() else v
    return result


def span(values):
    if not values:
        return 'unavailable'
    return f'{min(values)}/{statistics.median(values):g}/{max(values)}'


def summarize(lines, expected=30, clean=False):
    runs, launches, tasks = {}, {}, collections.defaultdict(list)
    totals = collections.Counter()
    for line in lines:
        kind = line.partition(' ')[0]
        if kind not in ('NETRUN', 'NETBEGIN', 'NETTASK', 'worker', 'NETEND',
                        'NETRESULT', 'retry'):
            continue
        data = fields(line)
        if kind == 'NETRUN':
            i = data['start']
            if i in runs:
                raise ValueError('Repeated run number')
            runs[i] = {}
        elif kind == 'NETBEGIN':
            runs[i]['start'] = data['at']
            if data['hz'] != 100 or data['period_ms'] != 50:
                raise ValueError('Changed clock')
        elif kind == 'NETTASK' and data['exec']:
            tasks[i, data['supervisor']].append(data)
        elif kind == 'worker':
            key = (i, data['launch'])
            if data['event'] == 'lab-launch':
                launches[key] = (data['code'], [])
            events = launches[key][1]
            if data['order'] != len(events) + 1:
                raise ValueError('Missing launcher label')
            events.append(data)
            totals[data['event']] += 1
        elif kind == 'retry':
            totals['retry'] += 1
        elif kind == 'NETEND':
            runs[i]['end'] = data['at']
            runs[i]['late'] = data['worst_late_ms']
        elif kind == 'NETRESULT':
            runs[i]['result'] = data['status']

    elapsed, late, connects, gaps, ready = [], [], [], [], []
    for i, run in runs.items():
        if run.get('result') != 0:
            print(f"start={i} status={run.get('result', 'incomplete')}")
        else:
            elapsed.append(run['end'] - run['start'])
            late.append(run['late'])
    for (i, launch), (pid, events) in launches.items():
        by_name = {e['event']: e['ms'] for e in events}
        init = by_name.get('init-before-reply')
        if init is not None and 'create-handoff' in by_name:
            connects.append(by_name['create-handoff'] - init)
        samples = tasks[i, pid]
        failed = 'failed-attempt' in by_name
        if not samples:
            print(f'start={i} launch={launch} no_NET_exec_sample')
        # Use the first observed failure, excluding the 500 ms window
        # during which the supervisor waits for the worker to finish.
        trouble = [e for e in events if (
            e['role'] == 'net' and e['event'] in
            ('relay-eof', 'worker-eof', 'lifetime-error', 'exit', 'signal',
             'refused', 'failed-attempt', 'late-exit', 'late-signal', 'sandbox-still-live')
            or e['event'] in ('net-watchdog', 'net-close', 'net-empty')
        )]
        if failed:
            samples = [s for s in samples if s['at'] <= launch + trouble[0]['ms']]
        quiet_ms, runnable_ms = gap(samples, False), gap(samples, True)
        gaps.append(quiet_ms)
        ready.append(runnable_ms)
        if failed:
            delta = trouble[0]['ms'] - init if init is not None else 'unseen'
            tab = samples[0]['tab'] if samples else 'unseen'
            print(f'start={i} tab={tab} launch={launch} since_init_ms={delta} '
                  f'unchanged_ms={quiet_ms} runnable_ms={runnable_ms}')
            for e in trouble:
                print(f"  order={e['order']} ms={e['ms']} role={e['role']} "
                      f"event={e['event']} code={e['code']}")

    print(f'starts={len(runs)} passed={len(elapsed)} launchers={len(launches)}')
    print(' '.join(f'{label}={totals[label]}' for label in (
        'init-before-reply', 'create-handoff', 'net-watchdog', 'net-close',
        'failed-attempt', 'retry')))
    print(f'cycle_ms={span(elapsed)} init_to_handoff_ms={span(connects)} '
          f'unchanged_ms={span(gaps)} runnable_ms={span(ready)} observer_late_ms={span(late)}')
    if clean:
        for _, events in launches.values():
            names = [event['event'] for event in events]
            if (names.count('init-before-reply') != 1 or names.count('create-handoff') != 1
                    or names.index('init-before-reply') > names.index('create-handoff')
                    or 'failed-attempt' in names or 'net-watchdog' in names):
                return False
        if totals['retry']:
            return False
    return (list(runs) == list(range(1, expected + 1)) and len(elapsed) == expected
            and len(launches) == 2 * expected + totals['retry']
            and totals['failed-attempt'] == totals['retry']
            and all(tasks[i, pid] for (i, _), (pid, _) in launches.items()))


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('starts', nargs='?', type=int, default=30)
    parser.add_argument('--clean', action='store_true',
                        help='Require every tab to hand off on the first attempt')
    args = parser.parse_args()
    sys.exit(0 if 1 <= args.starts <= 150 and summarize(sys.stdin, args.starts, args.clean) else 1)
