"""Bounded offline terrain-helper execution; never observes or kills other jobs."""
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import subprocess
import time

HEADROOM = 2 * 1024**3


def available_memory():
    if os.name == 'nt':
        class Status(ctypes.Structure):
            _fields_ = [('length', wintypes.DWORD), ('load', wintypes.DWORD)] + [
                (name, ctypes.c_ulonglong) for name in (
                    'total', 'available', 'page_total', 'page_available',
                    'virtual_total', 'virtual_available', 'extended')]
        status = Status()
        status.length = ctypes.sizeof(status)
        if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            raise OSError('GlobalMemoryStatusEx failed')
        return status.available
    values = dict(line.split(':', 1) for line in Path('/proc/meminfo').read_text().splitlines())
    return int(values['MemAvailable'].split()[0]) * 1024


def child_memory(process):
    if os.name == 'nt':
        class Counters(ctypes.Structure):
            _fields_ = [('size', wintypes.DWORD), ('faults', wintypes.DWORD)] + [
                (name, ctypes.c_size_t) for name in (
                    'peak_rss', 'rss', 'pool_peak', 'pool', 'nonpool_peak',
                    'nonpool', 'pagefile', 'peak_pagefile', 'private')]
        counters = Counters()
        counters.size = ctypes.sizeof(counters)
        function = ctypes.windll.psapi.GetProcessMemoryInfo
        function.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD]
        function.restype = wintypes.BOOL
        if not function(wintypes.HANDLE(int(process._handle)), ctypes.byref(counters), counters.size):
            raise OSError('GetProcessMemoryInfo failed for owned helper')
        return dict(rss=counters.rss, peak_rss=counters.peak_rss,
                    private=counters.private, peak_private=counters.peak_pagefile)
    status = dict(line.split(':', 1) for line in Path(f'/proc/{process.pid}/status').read_text().splitlines())
    read = lambda key: int(status.get(key, '0 kB').split()[0]) * 1024
    return dict(rss=read('VmRSS'), peak_rss=read('VmHWM'), private=read('VmData'), peak_private=read('VmPeak'))


def resource_preflight(budget, baseline=None):
    if budget < 1 or budget > 16384:
        raise ValueError('resident budget must be 1..16384')
    available = available_memory()
    projected = 0
    if budget > 4096:
        if not baseline or baseline.get('exit') != 0 or baseline.get('cause'):
            raise ValueError('wider capture requires a successful measured baseline')
        previous = baseline.get('resident_high_water', 0)
        peak = max(baseline.get('peak_rss', 0), baseline.get('peak_private', 0))
        if previous < 2800 or not peak:
            raise ValueError('baseline must measure at least2800 resident chunks and child memory')
        if budget > 8192 and baseline.get('resident_budget', 0) < 8192:
            raise ValueError('budget above8192 requires a measured8192-budget baseline')
        projected = int(peak * max(1, budget / previous) * 1.25)
    if available - projected < HEADROOM:
        raise ValueError('resource preflight leaves less than2GiB physical headroom')
    return dict(available_before=available, projected_child_bytes=projected,
                required_headroom_bytes=HEADROOM, resident_budget=budget)


def run_helper(command, receipt_path, budget=4096, baseline=None, timeout=600):
    """Always leave a resource receipt, including timeout/own-child termination."""
    receipt_path = Path(receipt_path)
    # Exclusive reservation precedes launching any process.
    with receipt_path.open('x', encoding='utf-8') as output:
        receipt = dict(command=list(map(str, command)), cause=None,
                       peak_rss=0, peak_private=0, resident_budget=budget)
        process = None
        began = time.monotonic()
        try:
            receipt.update(resource_preflight(budget, baseline))
            process = subprocess.Popen(command)
            receipt['pid'] = process.pid
            while process.poll() is None:
                memory = child_memory(process)
                for key in ('peak_rss', 'peak_private'):
                    receipt[key] = max(receipt[key], memory[key])
                available = available_memory()
                receipt['minimum_available_bytes'] = min(
                    receipt.get('minimum_available_bytes', available), available)
                if available < HEADROOM:
                    raise ValueError('owned helper stopped: physical headroom below2GiB')
                if time.monotonic()-began > timeout:
                    raise ValueError('owned helper timed out')
                time.sleep(.05)
            receipt['exit'] = process.returncode
        except BaseException as error:
            receipt['cause'] = str(error)
            if process is not None:
                if process.poll() is None:
                    process.terminate()
                process.wait(timeout=30)
                receipt['exit'] = process.returncode
            raise
        finally:
            receipt['seconds'] = time.monotonic()-began
            output.write(json.dumps(receipt, indent=2)+'\n')
    if receipt['exit']:
        raise ValueError('native helper failed: exit '+str(receipt['exit']))
    return receipt
