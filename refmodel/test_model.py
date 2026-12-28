import unittest

from .fuzz import Divergence, compare
from .model import Order, ReferenceBook, Result, Trade


class ReferenceTests(unittest.TestCase):
    def test_priority_and_partial_fills(self):
        book = ReferenceBook()
        book.submit("limit", Order(1, "B", 98, 5))
        book.submit("limit", Order(9, "B", 100, 3))
        book.submit("limit", Order(2, "B", 100, 4))
        first = book.submit("limit", Order(3, "S", 99, 2))
        self.assertEqual(first.trades, [Trade(9, 3, 100, 2)])
        second = book.submit("ioc", Order(4, "S", 99, 7))
        self.assertEqual(second.trades, [Trade(9, 4, 100, 1), Trade(2, 4, 100, 4)])
        self.assertEqual(second.cancelled_quantity, 2)
        self.assertEqual(book.snapshot(), (100, [Order(1, "B", 98, 5)]))
        self.assertTrue(book.cancel(1))
        self.assertFalse(book.cancel(1))

    def test_fok_counts_only_other_traders_and_commits_atomically(self):
        book = ReferenceBook()
        own = Order(1, "S", 100, 9, 0)
        book.submit("limit", own)
        book.submit("limit", Order(2, "S", 101, 4))
        book.submit("limit", Order(3, "S", 102, 5, 7))
        original = book.snapshot()
        failed = book.submit("fok", Order(4, "B", 101, 5, 0))
        self.assertEqual(failed, Result("InsufficientLiquidity"))
        self.assertEqual(book.snapshot(), original)
        filled = book.submit("fok", Order(4, "B", 101, 4, 0))
        self.assertEqual(filled.cancelled_makers, [own])
        self.assertEqual(filled.trades, [Trade(2, 4, 101, 4)])
        self.assertEqual(book.snapshot(), (101, [Order(3, "S", 102, 5, 7)]))

    def test_risk_boundaries_and_precedence(self):
        book = ReferenceBook(max_quantity=5, price_collar_ticks=2)
        book.submit("limit", Order(1, "S", 100, 5))
        book.submit("limit", Order(2, "B", 95, 3))
        book.submit("market", Order(3, "B", 0, 1))
        original = book.snapshot()
        self.assertEqual(original[0], 100)
        self.assertEqual(book.submit("limit", Order(1, "B", 103, 6)).rejection, "DuplicateId")
        self.assertEqual(book.submit("limit", Order(4, "B", 103, 6)).rejection, "MaxQuantityExceeded")
        self.assertEqual(book.submit("limit", Order(4, "B", 103, 5)).rejection, "PriceCollarExceeded")
        self.assertEqual(book.snapshot(), original)
        partial = book.submit("limit", Order(4, "B", 102, 5))
        self.assertEqual(partial.resting_quantity, 1)
        sweep = book.submit("market", Order(5, "S", 0, 5))
        self.assertEqual(sweep.trades, [Trade(4, 5, 102, 1), Trade(2, 5, 95, 3)])
        self.assertEqual(sweep.cancelled_quantity, 1)
        self.assertEqual(book.snapshot(), (95, []))

    def test_zero_quantity_does_not_cancel_own_maker(self):
        book = ReferenceBook()
        maker = Order(1, "S", 100, 1, 0)
        book.submit("limit", maker)
        for kind in ("limit", "market", "ioc", "fok"):
            self.assertEqual(book.submit(kind, Order(2, "B", 100, 0, 0)), Result())
            self.assertEqual(book.snapshot(), (None, [maker]))

    def test_prefix_ends_at_first_discrepancy_even_if_books_reconverge(self):
        with self.assertRaises(Divergence) as failure:
            compare(7, ["32", "5"], ["C 1", "C 2", "C 3"], ["a", "b", "c"], ["a", "x", "c"])
        message = str(failure.exception)
        self.assertIn("seed=7", message)
        self.assertTrue(message.endswith("prefix (2 inputs):\nC 1\nC 2"))
