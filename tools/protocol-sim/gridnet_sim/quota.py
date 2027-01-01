# SPDX-License-Identifier: GPL-3.0-only
"""How much of our airtime other people may spend (docs/threat-model.md D9).

Keys are free, so counting per identity limits nobody. Nodes we have known for
a while each get an allowance of their own, for what they sign; all strangers
share one, and so do all unsigned packets that come in by one interface,
whatever name is on them. A thousand
strangers are one stranger.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, Hashable

from .address import Address

# Accounts of acquaintances we keep at a time. The one closest to being full
# again makes room for another, since forgetting it gives away the least.
MAX_ACCOUNTS = 32


@dataclass(frozen=True)
class Allowance:
    burst: float
    rate: float  # per second


# In seconds of airtime on the interface concerned, so the mesh is nearly free.
RELAY_KNOWN = Allowance(burst=10.0, rate=0.02)
RELAY_STRANGERS = Allowance(burst=30.0, rate=0.10)
RELAY_UNSIGNED = Allowance(burst=30.0, rate=0.20)  # of each interface they come in by, so our own Terminal has one alone
# From the mesh to the powerline, strangers and unsigned ones each. There a
# packet costs a hundred times what its sender has spent.
RELAY_FROM_AIR = Allowance(burst=30.0, rate=0.01)
BROADCAST_KNOWN = Allowance(burst=3.0, rate=0.002)
BROADCAST_STRANGERS = Allowance(burst=3.0, rate=0.002)

# In packets, for the things a stranger can make us say about ourselves.
IDENT_ANSWERS = Allowance(burst=4, rate=1 / 300)  # signed, so each also stands in for a beacon
IDENT_ANSWERS_REMOTE = Allowance(burst=32, rate=1 / 120)  # each of these reaches one asker, not all
IDENT_REQUESTS = Allowance(burst=32, rate=1 / 60)
REFUSALS = Allowance(burst=5, rate=1 / 300)


class Quotas:
    def __init__(self) -> None:
        # When each account will be back at its burst. One number says it all:
        # what is missing now is the time until then, times the rate.
        self._full_at: Dict[Hashable, float] = {}

    def spend(self, account: Hashable, allowance: Allowance, amount: float, now: float) -> bool:
        """Take `amount` from `account`, or refuse and leave it as it was."""
        full_at = max(now, self._full_at.get(account, now)) + amount / allowance.rate
        if full_at - now > allowance.burst / allowance.rate + 1e-6:
            return False
        if account not in self._full_at and self._is_acquaintances(account):
            theirs = [a for a in self._full_at if self._is_acquaintances(a)]
            if len(theirs) >= MAX_ACCOUNTS:
                del self._full_at[min(theirs, key=self._full_at.__getitem__)]
        self._full_at[account] = full_at
        return True

    @staticmethod
    def _is_acquaintances(account: Hashable) -> bool:
        return isinstance(account, tuple) and isinstance(account[-1], Address)
