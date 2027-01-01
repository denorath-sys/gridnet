# SPDX-License-Identifier: GPL-3.0-only
"""Applications that write to each other, on Terminals that are C code from the Forth
to the packets, in the simulator's network."""

import unittest

from c_forth import CForth, app_name, unwrap, wrap
from test_node_in_simulator import Drop

from forth_vm.vm import StepLimitExceeded
from gridnet_sim.address import Address
from gridnet_sim.medium import Medium
from gridnet_sim.packet import MessageType
from gridnet_sim.simulator import Simulator
from test_forth import CORNER_SHOP

SHOP = """
: ORDERS S" ORDERS" ;
: ADD ( text file -- ) DUP LINES SWAP PUT-LINE ;
: SHOW ORDERS LINES 0 DO 0 I I ORDERS GET-LINE WRITE LOOP ;
: TAKE
  GET-MSG DUP S"  wants " JOIN ROT JOIN ORDERS ADD
  SHOW S" Thank you" SWAP SEND-MSG ;
: MAIN SHOW BEGIN MSG? IF TAKE THEN 200 WAIT AGAIN ;
MAIN
"""


class Applications(unittest.TestCase):
    def test_customer_and_shop_across_the_network(self):
        """Two Terminals, all in C from the applications to the packets."""
        sim = Simulator()
        sim.log_events = False
        air = Medium("wifi", bitrate_bps=1_000_000)
        homes = {}
        for name, last, program in (("shop", 99, SHOP), ("buyer", 11, CORNER_SHOP), ("other", 12, CORNER_SHOP)):
            homes[name] = (Drop(sim, Address(1, 3, 7, last), wifi_medium=air),
                           CForth(f"01.03.07.{last}", step_limit=300), program)
        chess = CForth("01.03.07.99")
        homes["buyer"][1].feed_keys("12")
        homes["other"][1].feed_keys("2")
        homes["buyer"][0].send_message(Address(1, 3, 7, 99), wrap(app_name("chess"), b"e4"), MessageType.APP_DATA)
        running, seen = {}, {name: 0 for name in homes}
        for _ in range(30):
            for name, (drop, vm, program) in homes.items():
                try:  # what the UI task will do
                    vm.run(program if name not in running else "MAIN")
                except StepLimitExceeded:
                    running[name] = True
                for m in vm.outbox:
                    drop.send_message(Address.parse(m.dst), wrap(app_name("shop"), m.payload), MessageType.APP_DATA)
                vm.outbox.clear()
                for pkt in drop.inbox[seen[name]:]:
                    app, text = unwrap(pkt.payload)
                    {app_name("shop"): vm, app_name("chess"): chess}[app].feed_message(str(pkt.src), text)
                seen[name] = len(drop.inbox)
            sim.run(sim.now + 5)
        screen = homes["shop"][1].screen.render().splitlines()
        self.assertEqual(sorted(screen[:3]), ["01.03.07.11 wants 1", "01.03.07.11 wants 2",
                                              "01.03.07.12 wants 2"])
        again = CForth("01.03.07.99", step_limit=300, disk=homes["shop"][1].disk)  # after a power cut
        with self.assertRaises(StepLimitExceeded):
            again.run(SHOP)
        self.assertEqual(again.screen.render().splitlines(), homes["shop"][1].screen.render().splitlines())
        for name, count in (("buyer", 2), ("other", 1)):
            homes[name][1].run(": READ BEGIN MSG? WHILE GET-MSG . . CR REPEAT ; READ")
            self.assertEqual(homes[name][1].output, "01.03.07.99Thank you\n" * count)
        self.assertEqual(chess.inbox, [("01.03.07.11", b"e4")])


if __name__ == "__main__":
    unittest.main()
