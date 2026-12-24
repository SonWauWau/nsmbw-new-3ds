#!/usr/bin/env python3
"""Tests tools/stack_arm.py (3DS stack estimate along the deepest guest call chain) on synthetic data."""
import os, sys, tempfile
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tools'))
import stack_arm
ok = bad = 0
def check(c, what):
    global ok, bad
    if c: ok += 1
    else: bad += 1; print('FAIL', what)
with tempfile.TemporaryDirectory() as d:
    p = os.path.join(d, 'su.tsv')
    open(p, 'w').write('__imp__sub_80000010\t100\tstatic\n__imp__sub_80000020\t40\tdynamic,bounded\n'
                       '__imp__sub_80000010\t60\tstatic\nwii_load_u32\t8\tstatic\n')
    su = stack_arm.load_su(p)
    check(su['__imp__sub_80000010'] == (100, 'static'), 'duplicate name keeps the biggest frame')
    total, missing, frames = stack_arm.chain_cost(su, ['__imp__sub_80000010', '__imp__sub_80000020', '__imp__sub_80000010'], 8)
    check(total == 100 + 40 + 100 + 3 * 8, f'sum along chain incl. per-call bytes ({total})')
    check(missing == [], 'no missing')
    total, missing, _ = stack_arm.chain_cost(su, ['__imp__sub_80000010', '__imp__sub_DEADBEEF'], 0)
    check(total == 100 and missing == ['__imp__sub_DEADBEEF'], 'unknown function counts 0 and is listed')
print(f'stack_arm: {ok} passed, {bad} failed')
sys.exit(1 if bad else 0)
