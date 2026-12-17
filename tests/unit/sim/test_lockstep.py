"""Lock-step co-simulation logic (DESIGN.md §8.1): wait for the fsw's TELEMETRY(t)."""

import asyncio

from ovsim.server import LockStep


def run(coro):
    return asyncio.run(coro)


def test_waits_for_the_matching_telemetry():
    async def scenario():
        ls = LockStep(True, timeout_s=1.0, max_misses=3)
        ls.arm(100)
        loop = asyncio.get_running_loop()
        loop.call_later(0.01, ls.on_telemetry, 99.0)   # stale: must not release
        loop.call_later(0.05, ls.on_telemetry, 100.0)  # the one we wait for
        t0 = loop.time()
        await ls.wait()
        return loop.time() - t0, ls.timeouts
    waited, timeouts = run(scenario())
    assert 0.04 <= waited < 0.5 and timeouts == 0


def test_reply_before_wait_is_not_missed():
    async def scenario():
        ls = LockStep(True, timeout_s=0.2, max_misses=3)
        ls.arm(5)
        ls.on_telemetry(5.0)   # the fsw answered before the clock started waiting
        await ls.wait()
        return ls.timeouts
    assert run(scenario()) == 0


def test_free_runs_after_repeated_timeouts_and_relocks():
    async def scenario():
        ls = LockStep(True, timeout_s=0.02, max_misses=3)
        for t in range(3):     # fsw silent
            ls.arm(t)
            await ls.wait()
        disengaged = not ls.engaged
        loop = asyncio.get_running_loop()
        t0 = loop.time()
        ls.arm(3)
        await ls.wait()        # free-running: returns at once
        fast = loop.time() - t0 < 0.01
        ls.on_telemetry(3.0)   # fsw back
        return disengaged, fast, ls.engaged, ls.timeouts
    disengaged, fast, relocked, timeouts = run(scenario())
    assert disengaged and fast and relocked and timeouts == 3


def test_disabled_never_waits():
    async def scenario():
        ls = LockStep(False, timeout_s=5.0, max_misses=3)
        ls.arm(1)
        await ls.wait()
        return ls.status()
    assert run(scenario()) == {"enabled": False, "engaged": False, "timeouts": 0}
