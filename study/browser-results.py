"""Validate browser-load.sh output. Print timings and counts, never guest text."""
import re
import statistics
import sys


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check(text):
    records = text.split('start=')
    require(len(records) == 11, 'expected ten starts')
    intervals = []
    for number, record in enumerate(records[1:], 1):
        body, separator, tail = record.partition(f'passed={number}\n')
        require(separator and body.startswith(f'{number}\n'), 'unexpected start order')
        require(number == 10 or not tail.strip(), 'unexpected data between starts')
        require('both tabs ready and closed\n' in body, 'unconfirmed close')
        phases = ['paint=0 1 ready ', 'shortcut=new-tab', 'paint=1 1 loading ',
                  'paint=1 1 ready ', 'paint=0 1 ready ']
        offset = 0
        for phase in phases:
            at = body.find(phase, offset)
            require(at >= offset, f'missing or reordered phase in start {number}')
            offset = at + len(phase)
        require(' failed ' not in body and ' full ' not in body, 'unexpected failure')
        intervals.append(timing(body))
    require('ten starts, pressure isolation and reload passed' in tail, 'incomplete pressure run')
    require('tab=1 generation=2 FULL' in tail, 'no pressure intervention')
    require('paint=1 2 failed' not in tail, 'generic failure flash')
    require('surviving tab painted a later scroll position' in tail, 'survivor unresponsive')
    phases = re.findall(r'^paint=(\d \d \w+)', tail, re.M)
    require('1 2 full' in phases and '0 1 scrolled' in phases and '1 3 ready' in phases
            and phases.index('1 2 full') < phases.index('0 1 scrolled') < phases.index('1 3 ready'),
            'missing or reordered recovery paints')
    peak = re.search(r'^tab=1 pressure usage=Ok\(Usage \{ .*?peak_bytes: (\d+)', tail, re.M)
    require(peak and 0 < int(peak[1]) <= 128 * 1024 * 1024, 'missing or excessive tab peak')
    return intervals, timing(tail), int(peak[1])


def timing(record):
    clock = [float(n) for n in re.findall(r'^guest_uptime_s=(\d+\.\d+)$', record, re.M)]
    ticks = [int(n) for n in re.findall(r'^load_task_ticks=(\d+)$', record, re.M)]
    require(len(clock) == 2 and clock[1] > clock[0], 'invalid guest time')
    require(len(ticks) == 4 and ticks[2] > ticks[0] and ticks[3] > ticks[1], 'missing CPU load')
    return clock[1] - clock[0]


if __name__ == '__main__':
    starts, pressure, peak = check(sys.stdin.read())
    print('two-tab cycles (s)', ' '.join(f'{value:.2f}' for value in starts))
    print(f'median={statistics.median(starts):.2f} s, pressure run={pressure:.2f} s')
    print(f'tab peak={peak} bytes ({peak / 1048576:.1f} MiB), generic failure paints=0')
