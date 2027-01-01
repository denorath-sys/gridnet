# SPDX-License-Identifier: GPL-3.0-only
"""Runnable demonstrations of the behaviors described in docs/protocol.md and
docs/routing.md. Each function builds a small network, drives it, and
returns the (sim, nodes) so a caller (run_demo.py or a test) can inspect the
outcome.
"""

from __future__ import annotations

import random

from .address import Address
from .medium import MESH_HOP_COST, Medium
from .node import Node
from .simulator import Simulator


def scenario_basic_exchange():
    """Two nodes, one PLC segment: A sends a message, B ACKs it."""
    sim = Simulator()
    plc = Medium("plc-segment", bitrate_bps=4800)
    a = Node(sim, Address.parse("01.03.07.11"), plc_medium=plc)
    b = Node(sim, Address.parse("01.03.07.12"), plc_medium=plc)

    a.send_message(b.address, b"corner shop: 2x bread, 1x milk")
    sim.run(5)
    return sim, {"a": a, "b": b}


def scenario_multihop_flood():
    """A and C don't share a medium — only the relay does — so the message
    only reaches C if flooding + repeat-once actually works."""
    sim = Simulator()
    seg_a = Medium("plc-seg-a", bitrate_bps=4800)
    seg_c = Medium("plc-seg-c", bitrate_bps=4800)

    a = Node(sim, Address.parse("01.03.07.11"), plc_medium=seg_a)
    relay = Node(sim, Address.parse("01.03.07.12"), plc_medium=seg_a)
    relay.attach_wifi(seg_c)
    c = Node(sim, Address.parse("01.03.08.01"), plc_medium=seg_c)

    a.send_message(c.address, b"is the shop open today?")
    sim.run(10)
    return sim, {"a": a, "relay": relay, "c": c}


def _show_routes(sim, node):
    for addr, entry in sorted(node.router.table.items()):
        sim.log(f"--- {node.address} reaches {addr} via {entry.next_hop}, cost {entry.cost} ---")


def scenario_routing():
    """Two phases joined by one mesh link: A -- L1 -- B ~~ mesh ~~ C -- L2 -- D.
    Neighbours are found by listening; only the two bridges ever send ROUTE,
    each telling its own phase what lies on the far side."""
    sim = Simulator()
    phase1 = Medium("L1", bitrate_bps=2400)
    phase2 = Medium("L2", bitrate_bps=2400)
    mesh = Medium("mesh", bitrate_bps=250_000, hop_cost=MESH_HOP_COST)

    a = Node(sim, Address.parse("01.03.07.11"), plc_medium=phase1)
    b = Node(sim, Address.parse("01.03.07.12"), plc_medium=phase1, wifi_medium=mesh)
    c = Node(sim, Address.parse("01.03.07.13"), plc_medium=phase2, wifi_medium=mesh)
    d = Node(sim, Address.parse("01.03.07.14"), plc_medium=phase2)

    sim.run(150)
    _show_routes(sim, a)
    return sim, {"a": a, "b": b, "c": c, "d": d}


def scenario_hidden_node():
    """A and C share a segment but cannot hear each other. B hears both and
    has no way to know that; A has to ask, and then C has to ask back."""
    sim = Simulator()
    plc = Medium("plc-segment", bitrate_bps=2400)
    a = Node(sim, Address.parse("01.03.07.11"), plc_medium=plc)
    b = Node(sim, Address.parse("01.03.07.12"), plc_medium=plc)
    c = Node(sim, Address.parse("01.03.07.13"), plc_medium=plc)
    plc.block(a.id, c.id)

    sim.run(60)
    a.send_message(c.address, b"are you on this wire?")
    sim.run(sim.now + 240)
    return sim, {"a": a, "b": b, "c": c}


def scenario_broadcast():
    """Two halves of a segment that hear each other only through B. An
    emergency broadcast from A reaches everyone, because B's surroundings
    differ from A's and B can tell."""
    sim = Simulator()
    plc = Medium("plc-segment", bitrate_bps=2400)
    names = {"a": 11, "a2": 12, "b": 13, "c": 14, "c2": 15}
    nodes = {n: Node(sim, Address(1, 3, 7, unit), plc_medium=plc) for n, unit in names.items()}
    for left in ("a", "a2"):
        for right in ("c", "c2"):
            plc.block(nodes[left].id, nodes[right].id)

    sim.run(60)
    nodes["a"].broadcast(b"gas leak, building 7, get out")
    sim.run(sim.now + 30)
    return sim, nodes


def scenario_store_and_forward():
    """A sends to C while C is offline; C joins the segment later and the
    message is delivered on the next periodic retry — not re-sent from
    scratch, the same outbox entry just gets picked up again."""
    sim = Simulator()
    plc = Medium("plc-segment", bitrate_bps=4800)
    a = Node(sim, Address.parse("01.03.07.11"), plc_medium=plc)
    c_addr = Address.parse("01.03.07.13")

    a.send_message(c_addr, b"welcome to the building")
    sim.run(45)  # C is unreachable — message sits in the outbox, gets retried

    c = Node(sim, c_addr, plc_medium=plc)
    sim.run(sim.now + 35)  # wait for the next retry interval to pick it up
    return sim, {"a": a, "c": c}


def scenario_channel_choice():
    """Two nodes share both a wire and the mesh. Traffic takes the mesh because
    it is cheaper, not because anything is broken; when the mesh link fades,
    the first retry gets through on the wire. Nobody declares a channel dead."""
    sim = Simulator()
    plc = Medium("plc-segment", bitrate_bps=4800)
    mesh = Medium("mesh", bitrate_bps=250_000, hop_cost=MESH_HOP_COST)

    a = Node(sim, Address.parse("01.03.07.11"), plc_medium=plc, wifi_medium=mesh)
    b = Node(sim, Address.parse("01.03.07.12"), plc_medium=plc, wifi_medium=mesh)

    sim.run(60)
    a.send_message(b.address, b"over the air")
    sim.run(sim.now + 2)

    mesh.block(a.id, b.id)
    sim.log("--- mesh link fades ---")
    a.send_message(b.address, b"over the wire")
    sim.run(sim.now + 35)
    return sim, {"a": a, "b": b}


def scenario_outage():
    """Four flats in a row, each with a Terminal and an Adapter. Mains fails, and
    the Terminals pass a message on from flat to flat by themselves."""
    sim = Simulator()
    plc = Medium("plc", 4800, rng=random.Random(1))
    wifi = Medium("wifi", 250_000, rng=random.Random(2), hop_cost=MESH_HOP_COST)
    flats = []
    for i in range(4):
        link = Medium(f"link {i + 1}", 1_000_000, rng=random.Random(i), hop_cost=MESH_HOP_COST)
        adapter = Node(sim, Address(1, 1, 1, 129 + i), plc, wifi, link, rng=random.Random(i))
        terminal = Node(sim, Address(1, 1, 1, 1 + i), None, wifi, link, rng=random.Random(i))
        terminal.switch(wifi, False)
        for other in flats[:-1]:  # radio reaches the next flat only
            for a in (adapter, terminal):
                for b in other[:2]:
                    wifi.block(a.id, b.id)
        flats.append((adapter, terminal, link))
    sim.run(600)
    sim.log("--- mains fails ---")
    for adapter, terminal, link in flats:
        for medium in (plc, wifi, link):
            adapter.switch(medium, False)
        terminal.switch(link, False)
        terminal.switch(wifi, True)
    first, last = flats[0][1], flats[-1][1]
    first.send_message(last.address, b"Is your power out as well?")
    sim.run(sim.now + 60)
    return sim, {"first": first, "last": last}


SCENARIOS = {
    "basic-exchange": scenario_basic_exchange,
    "multihop-flood": scenario_multihop_flood,
    "routing": scenario_routing,
    "hidden-node": scenario_hidden_node,
    "broadcast": scenario_broadcast,
    "store-and-forward": scenario_store_and_forward,
    "channel-choice": scenario_channel_choice,
    "outage": scenario_outage,
}
