"""How much of our airtime other people may spend (docs/threat-model.md D9).

Keys are free, so counting per identity limits nobody. Nodes we have known for
a while each get an allowance of their own, for what they sign; all strangers
share one, and so do all unsigned packets, whatever name is on them. A thousand
strangers are one stranger.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, Hashable


@dataclass(frozen=True)
class Allowance:
    burst: float
    rate: float  # per second


# In seconds of airtime on the interface concerned, so the mesh is nearly free.
RELAY_KNOWN = Allowance(burst=10.0, rate=0.02)
RELAY_STRANGERS = Allowance(burst=30.0, rate=0.10)
RELAY_UNSIGNED = Allowance(burst=30.0, rate=0.20)
BROADCAST_KNOWN = Allowance(burst=3.0, rate=0.002)
BROADCAST_STRANGERS = Allowance(burst=3.0, rate=0.002)

# In packets, for the things a stranger can make us say about ourselves.
IDENT_ANSWERS = Allowance(burst=4, rate=1 / 300)  # signed, so each also stands in for a beacon
IDENT_ANSWERS_REMOTE = Allowance(burst=32, rate=1 / 120)  # each of these reaches one asker, not all
IDENT_REQUESTS = Allowance(burst=32, rate=1 / 60)
REFUSALS = Allowance(burst=5, rate=1 / 300)


class Quotas:
    def __init__(self) -> None:
        self._levels: Dict[Hashable, tuple] = {}

    def spend(self, account: Hashable, allowance: Allowance, amount: float, now: float) -> bool:
        """Take `amount` from `account`, or refuse and leave it as it was."""
        level, since = self._levels.get(account, (allowance.burst, now))
        level = min(allowance.burst, level + (now - since) * allowance.rate)
        granted = amount <= level
        self._levels[account] = (level - amount if granted else level, now)
        return granted
