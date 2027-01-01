# SPDX-License-Identifier: GPL-3.0-only
import unittest

from forth_vm.gridnet import (
    BROADCAST_ADDR,
    MAX_BROADCAST_SIZE,
    MAX_MESSAGE_SIZE,
    RATE_LIMIT_MAX,
    GridnetVM,
    SandboxViolation,
)
from forth_vm.vm import ForthError


def send(vm, text, dst):
    vm.run(f'S" {text}" S" {dst}" SEND-MSG')


class TestScreen(unittest.TestCase):
    def test_write_places_text_at_row_col(self):
        vm = GridnetVM()
        vm.run('0 0 S" hello" WRITE')
        self.assertTrue(vm.screen.render().splitlines()[0].startswith("hello"))

    def test_write_at_nonzero_row_leaves_earlier_rows_blank(self):
        vm = GridnetVM()
        vm.run('5 2 S" hi" WRITE')
        lines = vm.screen.render().splitlines()
        self.assertEqual(lines[0], "")
        self.assertEqual(lines[1], "")
        self.assertTrue(lines[2].startswith("     hi"))  # 5 leading spaces

    def test_write_clips_past_right_edge_instead_of_wrapping_or_erroring(self):
        vm = GridnetVM()
        vm.run(f'75 0 S" {"X" * 20}" WRITE')  # would run off the 80-column edge
        line = vm.screen.render().splitlines()[0]
        self.assertEqual(len(line), 80)
        self.assertTrue(line.endswith("X" * 5))

    def test_write_below_bottom_row_is_silently_ignored(self):
        vm = GridnetVM()
        vm.run('0 999 S" off screen" WRITE')  # should not raise, not appear anywhere
        self.assertNotIn("off screen", vm.screen.render())

    def test_page_clears_the_screen(self):
        vm = GridnetVM()
        vm.run('0 0 S" hello" WRITE PAGE')
        self.assertEqual(vm.screen.render().strip(), "")  # 25 blank rows, still newline-joined


class TestKeyboard(unittest.TestCase):
    def test_key_query_reflects_queue_state(self):
        vm = GridnetVM()
        vm.run("KEY? .")
        self.assertEqual(vm.output, "0")  # FALSE — nothing queued
        vm.clear_output()
        vm.feed_keys("1")
        vm.run("KEY? .")
        self.assertEqual(vm.output, "-1")  # TRUE

    def test_key_pops_in_order_and_drains_the_queue(self):
        vm = GridnetVM()
        vm.feed_keys("12")
        vm.run("KEY . KEY . KEY? .")
        self.assertEqual(vm.output, str(ord("1")) + str(ord("2")) + "0")

    def test_key_with_empty_queue_raises(self):
        vm = GridnetVM()
        with self.assertRaises(ForthError):
            vm.run("KEY")


class TestSendMsgSandbox(unittest.TestCase):
    def test_successful_send_recorded_with_locked_source_address(self):
        vm = GridnetVM(address="01.03.07.11")
        vm.run('S" order: bread" S" 01.03.07.12" SEND-MSG')
        self.assertEqual(len(vm.outbox), 1)
        sent = vm.outbox[0]
        self.assertEqual(sent.src, "01.03.07.11")
        self.assertEqual(sent.dst, "01.03.07.12")
        self.assertEqual(sent.payload, b"order: bread")

    def test_no_word_exists_to_change_the_source_address(self):
        # "Address lock" is enforced by omission: there's simply no builtin
        # that writes to vm.address, so a sandboxed app cannot spoof it.
        vm = GridnetVM(address="01.03.07.11")
        for word in ("ADDRESS!", "SRC!"):
            with self.assertRaises(ForthError):
                vm.run(f'S" 01.03.07.12" {word}')
        vm.run(': TRY-EVERYTHING 1 2 3 DROP DROP DROP ; TRY-EVERYTHING')
        self.assertEqual(vm.address, "01.03.07.11")

    def test_oversized_payload_rejected(self):
        vm = GridnetVM()
        with self.assertRaises(SandboxViolation):
            send(vm, "x" * (MAX_MESSAGE_SIZE + 1), "01.03.07.12")
        self.assertEqual(vm.outbox, [])

    def test_broadcast_has_less_room(self):
        vm = GridnetVM(allow_broadcast=True)
        send(vm, "x" * MAX_BROADCAST_SIZE, "FF.FF.FF.FF")
        with self.assertRaises(SandboxViolation):
            send(vm, "x" * (MAX_BROADCAST_SIZE + 1), "FF.FF.FF.FF")
        self.assertEqual(len(vm.outbox), 1)

    def test_payload_at_exactly_the_limit_is_accepted(self):
        vm = GridnetVM()
        send(vm, "x" * MAX_MESSAGE_SIZE, "01.03.07.12")
        self.assertEqual(len(vm.outbox), 1)

    def test_int_payload_accepted_as_a_single_byte(self):
        # e.g. sending a raw KEY result without converting it to text first
        vm = GridnetVM()
        vm.run('49 S" 01.03.07.12" SEND-MSG')
        self.assertEqual(vm.outbox[0].payload, b"1")

    def test_unsupported_payload_type_rejected(self):
        vm = GridnetVM()
        with self.assertRaises(SandboxViolation):
            vm._do_send([1, 2, 3], "01.03.07.12")

    def test_destination_must_be_an_address(self):
        for dst in ('S" shop"', 'S" 1.2.3"', 'S" 1.2.3.256"', "7"):
            with self.assertRaises(ForthError):
                GridnetVM().run(f'S" hi" {dst} SEND-MSG')

    def test_character_outside_ascii_is_sent_as_utf_8(self):
        vm = GridnetVM(allow_broadcast=True)
        vm.feed_keys("ğ")
        vm.run("KEY BROADCAST SEND-MSG")
        self.assertEqual(vm.outbox[0].payload, "ğ".encode())

    def test_broadcast_without_permission_rejected(self):
        vm = GridnetVM(allow_broadcast=False)
        with self.assertRaises(SandboxViolation):
            vm.run(f'S" hi all" S" {BROADCAST_ADDR}" SEND-MSG')

    def test_broadcast_word_and_permission_together_succeed(self):
        vm = GridnetVM(allow_broadcast=True)
        vm.run('S" hi all" BROADCAST SEND-MSG')
        self.assertEqual(vm.outbox[0].dst, BROADCAST_ADDR)

    def test_too_fast_has_to_wait(self):
        vm = GridnetVM()
        vm.run(': MANY 12 0 DO I S" 01.03.07.12" SEND-MSG 10 WAIT LOOP ; MANY')
        self.assertEqual([m.payload[0] for m in vm.outbox], list(range(12)))
        times = [round(m.timestamp * 1000) for m in vm.outbox]
        self.assertEqual(times, [0, 10, 20, 30, 40, 1000, 1010, 1020, 1030, 1040, 2000, 2010])

    def test_rate_limit_window_clears_after_wait(self):
        vm = GridnetVM()
        for _ in range(RATE_LIMIT_MAX):
            send(vm, "msg", "01.03.07.12")
        vm.run("1100 WAIT")
        send(vm, "after the window", "01.03.07.12")
        self.assertEqual(vm.outbox[-1].timestamp, 1.1)  # at once

    def test_wait_word_advances_virtual_clock_not_real_time(self):
        vm = GridnetVM()
        vm.run("1500 WAIT")
        self.assertEqual(vm.now, 1.5)


class TestReceiving(unittest.TestCase):
    def test_text_and_sender(self):
        vm = GridnetVM()
        vm.run("MSG? .")
        vm.feed_message("1.3.7.112", "2 süt".encode())
        vm.run("MSG? . GET-MSG MSG? .")
        self.assertEqual(vm.stack, ["2 süt", "01.03.07.112"])
        self.assertEqual(vm.output, "0-10")

    def test_the_sender_is_an_address_to_answer_to(self):
        vm = GridnetVM()
        vm.feed_message("01.03.07.12", b"hi")
        vm.run('GET-MSG DUP S" 01.03.07.12" = . SEND-MSG')
        self.assertEqual((vm.outbox[0].dst, vm.outbox[0].payload, vm.output), ("01.03.07.12", b"hi", "-1"))

    def test_none_there(self):
        vm = GridnetVM()
        with self.assertRaises(ForthError):
            vm.run("GET-MSG")

    def test_in_the_order_they_came(self):
        vm = GridnetVM()
        for i in range(3):
            vm.feed_message("01.03.07.12", b"%d" % i)
        vm.run(": ALL BEGIN MSG? WHILE GET-MSG DROP . REPEAT ; ALL")
        self.assertEqual(vm.output, "012")

    def test_twenty_that_waited_can_all_be_answered(self):
        vm = GridnetVM()
        for i in range(20):
            vm.feed_message("01.03.07.12", b"order")
        vm.run(': ALL BEGIN MSG? WHILE GET-MSG SWAP DROP S" thanks" SWAP SEND-MSG REPEAT ; ALL')
        self.assertEqual(len(vm.outbox), 20)
        self.assertEqual(vm.now, 3)

    def test_looking_into_a_text(self):
        vm = GridnetVM()
        vm.run('S" aş╔" DUP LENGTH . DUP 1 CHAR-AT EMIT DUP 2 CHAR-AT . S" " LENGTH .')
        self.assertEqual(vm.output, "3ş95560")
        for wrong in ('S" ab" 2 CHAR-AT', 'S" ab" -1 CHAR-AT', "5 LENGTH", "5 0 CHAR-AT", 'S" a" S" b" CHAR-AT'):
            with self.assertRaises(ForthError):
                vm.run(wrong)

    def test_a_number_arrives_as_one_character(self):
        vm = GridnetVM()
        vm.run('1000 S" 01.03.07.12" SEND-MSG')
        vm.feed_message("01.03.07.12", vm.outbox[0].payload)
        vm.run("GET-MSG DROP 0 CHAR-AT .")
        self.assertEqual(vm.output, "1000")

    def test_any_bytes_can_arrive(self):
        for payload, text in ((b"", ""), (b"\xff\x00a", "?\0a"), (b"a\xc4", "a?"), (b"\xc0\x80", "??"),
                              (b"\xed\xa0\x80", "???"), (b"\xe2\x95x", "??x"), (b"\xf4\x90\x80\x80", "????"),
                              ("😀".encode(), "😀")):
            vm = GridnetVM()
            vm.feed_message("01.03.07.12", payload)
            vm.run("GET-MSG DROP DUP LENGTH SWAP")
            self.assertEqual(vm.stack, [len(text), text])


class TestTexts(unittest.TestCase):
    def run_one(self, text):
        vm = GridnetVM()
        vm.run(text)
        return vm.stack

    def test_join(self):
        self.assertEqual(self.run_one('S" Total: " 45 >TEXT JOIN S"  TL" JOIN'), ["Total: 45 TL"])
        self.assertEqual(self.run_one(f'S" {"x" * 200}" S" {"y" * 55}" JOIN LENGTH'), [255])
        with self.assertRaises(ForthError):
            self.run_one(f'S" {"x" * 200}" S" {"y" * 56}" JOIN')
        with self.assertRaises(ForthError):
            self.run_one('S" a" 5 JOIN')

    def test_part(self):
        for start, count, found in ((0, 2, "şe"), (1, 1, "e"), (2, 99, "ker"), (9, 1, ""), (0, 0, ""),
                                    (1, 2147483647, "eker")):
            self.assertEqual(self.run_one(f'S" şeker" {start} {count} PART'), [found])
        for wrong in ("-1 1", "0 -1"):
            with self.assertRaises(ForthError):
                self.run_one(f'S" abc" {wrong} PART')

    def test_position(self):
        for text, wanted, found in (("2 şeker", " ", 1), ("şış", "ş", 0), ("ışık", "ık", 2), ("abc", "abcd", -1),
                                    ("aab", "ab", 1), ("abc", "x", -1)):
            self.assertEqual(self.run_one(f'S" {text}" S" {wanted}" POSITION'), [found])
        self.assertEqual(self.run_one('S" " S" " POSITION S" a" S" " POSITION'), [0, 0])

    def test_numbers(self):
        for text, found in (("45", [45, -1]), ("-7", [-7, -1]), ("+7", [7, -1]), ("2147483647", [2147483647, -1]),
                            ("-2147483648", [-2147483648, -1]), ("2147483648", [0, 0]), ("", [0, 0]), ("-", [0, 0]),
                            ("4 ", [0, 0]), ("4a", [0, 0]), ("9" * 30, [0, 0])):
            self.assertEqual(self.run_one(f'S" {text}" >NUMBER'), found)
        self.assertEqual(self.run_one("-2147483648 >TEXT 0 >TEXT"), ["-2147483648", "0"])

    def test_first_word_of_an_order(self):
        self.assertEqual(self.run_one(
            ': AMOUNT DUP S"  " POSITION 0 SWAP PART >NUMBER DROP ; S" 12 bread" AMOUNT 3 *'), [36])

    def test_typing_a_text(self):
        vm = GridnetVM()
        vm.feed_keys("Ayşe\n")
        vm.run(': ASK S" " BEGIN KEY DUP 10 <> WHILE >CHAR JOIN REPEAT DROP ; ASK')
        self.assertEqual(vm.stack, ["Ayşe"])


class TestFiles(unittest.TestCase):
    def test_lines(self):
        vm = GridnetVM()
        vm.run(': ADD DUP LINES SWAP PUT-LINE ; S" LOG" LINES S" a" S" log" ADD S" b" S" LOG" ADD S" LOG" LINES')
        self.assertEqual(vm.stack, [0, 2])
        self.assertEqual(vm.files, {"LOG": ["a", "b"]})
        vm.run('S" c" 0 S" LOG" PUT-LINE 0 S" LOG" GET-LINE 1 S" LOG" GET-LINE')
        self.assertEqual(vm.stack[2:], ["c", "b"])
        vm.run('S" LOG" ERASE S" LOG" LINES S" NONE" ERASE')
        self.assertEqual(vm.stack[-1], 0)

    def test_errors(self):
        vm = GridnetVM()
        vm.run('S" a" 0 S" F" PUT-LINE')
        for wrong in ('1 S" F" GET-LINE', '-1 S" F" GET-LINE', '0 S" G" GET-LINE', 'S" x" 2 S" F" PUT-LINE',
                      'S" x" -1 S" F" PUT-LINE', '5 0 S" F" PUT-LINE', "5 LINES"):
            with self.assertRaises(ForthError):
                vm.run(wrong)
        self.assertEqual(vm.files, {"F": ["a"]})

    def test_names_cannot_lead_elsewhere(self):
        for name in ("../SHOP", "A/B", "A.00", "", "NINECHARS", "Ş", "A B"):
            for use in ("LINES", "ERASE", "0 SWAP GET-LINE"):
                with self.assertRaises(ForthError):
                    GridnetVM().run(f'S" {name}" {use}')

    def test_only_so_much_room(self):
        vm = GridnetVM()
        vm.run(': FILL 1009 0 DO S" x" I S" A" PUT-LINE LOOP ; FILL S" y" 0 S" B" PUT-LINE'.replace("1009", "1008"))
        with self.assertRaises(ForthError):
            vm.run('S" z" 0 S" C" PUT-LINE')
        vm.run('S" y" 1 S" B" PUT-LINE S" y" 1007 S" A" PUT-LINE S" B" ERASE S" z" 0 S" C" PUT-LINE')
        self.assertEqual(vm.files["C"], ["z"])

    def test_writing_all_the_time_has_to_wait(self):
        vm = GridnetVM()
        vm.run(': WEAR 1000 0 DO S" x" 0 S" A" PUT-LINE LOOP ; WEAR')
        self.assertEqual(vm.now, 0)
        vm.run('S" x" 0 S" A" PUT-LINE S" A" ERASE')
        self.assertEqual(vm.now, 10)


class TestCornerShopIntegration(unittest.TestCase):
    """End-to-end: the actual top-level README's corner-shop idea, adapted to
    use real KEY?/KEY (the README's one-liner `KEY? SEND-MSG` was
    illustrative pseudocode — KEY? is a boolean check in real Forth, so the
    working equivalent checks it, then reads the key, then sends)."""

    def test_menu_selection_gets_sent_once_a_key_is_available(self):
        vm = GridnetVM(address="01.03.07.11")
        vm.run("""
            : HEADER
                0 0 S" +---------------+" WRITE
                0 1 S" |  CORNER SHOP  |" WRITE
                0 2 S" +---------------+" WRITE ;
            : ORDER
                HEADER
                0 4 S" 1. Bread  2. Milk" WRITE
                KEY? IF KEY S" 01.03.07.99" SEND-MSG THEN ;
        """)
        vm.run("ORDER")  # no key queued yet — should do nothing
        self.assertEqual(vm.outbox, [])

        vm.feed_keys("1")
        vm.run("ORDER")
        self.assertEqual(len(vm.outbox), 1)
        self.assertEqual(vm.outbox[0].payload, b"1")
        self.assertIn("CORNER SHOP", vm.screen.render())


if __name__ == "__main__":
    unittest.main()
