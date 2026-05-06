#!/usr/bin/env python3
"""Generate realistic mock market-data CSV for replay/backtesting demos."""

from __future__ import annotations

import argparse
import csv
import os
import random
import tempfile
from dataclasses import dataclass, field
from pathlib import Path


EVENT_TYPES = ("QUOTE", "ADD", "MODIFY", "CANCEL", "TRADE", "SNAPSHOT")
VENUES = ("NASDAQ", "NYSE", "ARCA", "IEX", "BATS")
FLAGS = ("REG", "OPEN", "CLOSE", "ODDLOT", "AUCTION", "HALT_RESUME")


@dataclass(frozen=True)
class SymbolProfile:
    base_price: float
    liquidity: int
    volatility_bps: float
    venue_weights: tuple[int, int, int, int, int]
    event_weights: tuple[int, int, int, int, int]


@dataclass
class BookState:
    symbol: str
    mid_price: int
    spread: int
    bid_qty: int
    ask_qty: int
    profile: SymbolProfile
    sequence: int = 1
    active_bid_orders: list[int] = field(default_factory=list)
    active_ask_orders: list[int] = field(default_factory=list)

    @property
    def bid_price(self) -> int:
        return self.mid_price - self.spread // 2

    @property
    def ask_price(self) -> int:
        return self.mid_price + self.spread // 2


def positive_int(value: str) -> int:
    parsed = int(value)
    if parsed <= 0:
        raise argparse.ArgumentTypeError("value must be positive")
    return parsed


def price_to_scaled(price: float, scale: int) -> int:
    return int(round(price * scale))


def session_phase(row_index: int, total_rows: int) -> str:
    progress = row_index / max(1, total_rows)
    if progress < 0.08:
        return "OPEN"
    if progress > 0.92:
        return "CLOSE"
    return "REG"


def random_walk_book(
    book: BookState,
    rng: random.Random,
    tick_size: int,
    phase: str,
) -> None:
    vol = book.profile.volatility_bps
    if phase in {"OPEN", "CLOSE"}:
        vol *= 1.8

    move_span = max(2, min(20, int(vol)))
    move_ticks = int(round(rng.gauss(0.0, move_span / 3.0)))
    move_ticks = max(-move_span, min(move_span, move_ticks))
    if rng.random() < 0.006:
        move_ticks += rng.choice((-1, 1)) * rng.randint(4, 20)
    book.mid_price = max(tick_size, book.mid_price + move_ticks * tick_size)

    spread_choices = (2, 4, 6, 8, 10, 14, 20)
    spread_weights = (58, 23, 9, 5, 3, 1, 1)
    if phase in {"OPEN", "CLOSE"}:
        spread_weights = (42, 25, 14, 8, 5, 3, 3)
    spread_ticks = rng.choices(spread_choices, weights=spread_weights)[0]
    book.spread = spread_ticks * tick_size

    base_liquidity = book.profile.liquidity
    phase_mult = 1.7 if phase in {"OPEN", "CLOSE"} else 1.0
    book.bid_qty = max(1, int(rng.lognormvariate(0.0, 0.55) * base_liquidity * phase_mult))
    book.ask_qty = max(1, int(rng.lognormvariate(0.0, 0.55) * base_liquidity * phase_mult))


def choose_event(
    row_index: int,
    snapshot_every: int,
    rng: random.Random,
    book: BookState,
    phase: str,
) -> str:
    if snapshot_every and row_index % snapshot_every == 0:
        return "SNAPSHOT"
    weights = list(book.profile.event_weights)
    if phase in {"OPEN", "CLOSE"}:
        weights[1] += 5
        weights[2] += 4
        weights[4] += 8
    return rng.choices(
        EVENT_TYPES[:-1],
        weights=weights,
        k=1,
    )[0]


def choose_flag(phase: str, rng: random.Random) -> str:
    if phase == "OPEN" and rng.random() < 0.04:
        return "OPEN"
    if phase == "CLOSE" and rng.random() < 0.04:
        return "CLOSE"
    return rng.choices(FLAGS, weights=(92, 1, 1, 4, 1, 1), k=1)[0]


def choose_order_id(
    book: BookState,
    side: str,
    event_type: str,
    next_order_id: int,
    rng: random.Random,
) -> tuple[int, int]:
    orders = book.active_bid_orders if side == "BID" else book.active_ask_orders
    if event_type == "ADD" or not orders:
        next_order_id += 1
        orders.append(next_order_id)
        return next_order_id, next_order_id

    order_id = rng.choice(orders)
    if event_type == "CANCEL":
        orders.remove(order_id)
    return order_id, next_order_id


def make_row(
    *,
    row_index: int,
    book: BookState,
    event_type: str,
    venue: str,
    ts_exchange_ns: int,
    ts_recv_ns: int,
    order_id: int,
    trade_id: int,
    rng: random.Random,
    tick_size: int,
    phase: str,
    forced_side: str | None = None,
) -> dict[str, int | str]:
    side = "NONE"
    price = 0
    qty = 0

    if event_type in {"ADD", "MODIFY", "CANCEL"}:
        side = forced_side or rng.choice(("BID", "ASK"))
        touch = book.bid_price if side == "BID" else book.ask_price
        level_offset = rng.choices((0, 1, 2, 3, 4, 5, 8, 13), weights=(35, 22, 15, 10, 7, 5, 4, 2))[0] * tick_size
        price = touch - level_offset if side == "BID" else touch + level_offset
        qty = max(1, int(rng.lognormvariate(4.6, 0.9) // 10) * 10)
    elif event_type == "TRADE":
        side = rng.choice(("BUY", "SELL"))
        price = book.ask_price if side == "BUY" else book.bid_price
        qty = rng.choices((1, 10, 25, 50, 100, 200, 300, 500, 1000, 2500), weights=(8, 8, 8, 18, 25, 14, 8, 6, 4, 1))[0]
    elif event_type == "QUOTE":
        qty = 0
    elif event_type == "SNAPSHOT":
        qty = book.bid_qty + book.ask_qty

    flag = choose_flag(phase, rng)

    return {
        "ts_exchange_ns": ts_exchange_ns,
        "ts_recv_ns": ts_recv_ns,
        "venue": venue,
        "symbol": book.symbol,
        "seq": book.sequence,
        "event_type": event_type,
        "side": side,
        "order_id": order_id if event_type in {"ADD", "MODIFY", "CANCEL"} else 0,
        "price": price,
        "qty": qty,
        "bid_px": book.bid_price,
        "bid_qty": book.bid_qty,
        "ask_px": book.ask_price,
        "ask_qty": book.ask_qty,
        "trade_id": trade_id if event_type == "TRADE" else 0,
        "flags": flag,
    }


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Generate realistic mock market-data CSV."
    )
    parser.add_argument(
        "-o",
        "--output",
        type=Path,
        default=Path("data/mock_market_data.csv"),
        help="output CSV path",
    )
    parser.add_argument(
        "-n",
        "--rows",
        type=positive_int,
        default=1_000_000,
        help="number of rows to generate",
    )
    parser.add_argument(
        "--symbols",
        default="AAPL,MSFT,NVDA,AMZN,META,GOOG,TSLA,AMD",
        help="comma-separated symbols",
    )
    parser.add_argument(
        "--seed",
        type=int,
        default=42,
        help="random seed; use different seed for different file",
    )
    parser.add_argument(
        "--start-ts-ns",
        type=int,
        default=1_714_567_890_000_000_000,
        help="first exchange timestamp in nanoseconds",
    )
    parser.add_argument(
        "--tick-scale",
        type=positive_int,
        default=1_000_000,
        help="price scale; 1_000_000 means $150.25 -> 150250000",
    )
    parser.add_argument(
        "--snapshot-every",
        type=int,
        default=10_000,
        help="emit snapshot every N rows; 0 disables",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    rng = random.Random(args.seed)
    symbols = [symbol.strip().upper() for symbol in args.symbols.split(",") if symbol.strip()]
    if not symbols:
        raise SystemExit("at least one symbol required")

    tick_size = max(1, price_to_scaled(0.01, args.tick_scale))
    profiles = {
        "AAPL": SymbolProfile(175.25, 1900, 2.2, (38, 24, 15, 8, 15), (41, 20, 15, 8, 16)),
        "MSFT": SymbolProfile(420.10, 1500, 1.8, (35, 28, 14, 8, 15), (44, 18, 14, 7, 17)),
        "NVDA": SymbolProfile(880.50, 2200, 5.5, (40, 18, 16, 6, 20), (35, 23, 17, 8, 17)),
        "AMZN": SymbolProfile(185.35, 1700, 2.6, (30, 28, 18, 8, 16), (42, 19, 14, 8, 17)),
        "META": SymbolProfile(510.80, 1300, 3.0, (33, 24, 18, 8, 17), (40, 19, 16, 8, 17)),
        "GOOG": SymbolProfile(165.45, 1100, 2.0, (32, 25, 17, 10, 16), (45, 17, 14, 7, 17)),
        "TSLA": SymbolProfile(175.75, 2600, 7.5, (34, 20, 18, 7, 21), (31, 25, 18, 9, 17)),
        "AMD": SymbolProfile(155.20, 2100, 4.4, (36, 20, 18, 7, 19), (36, 23, 16, 8, 17)),
    }

    books = {
        symbol: (
            lambda profile: BookState(
                symbol=symbol,
                mid_price=price_to_scaled(profile.base_price, args.tick_scale),
                spread=2 * tick_size,
                bid_qty=rng.randint(5, 30) * 100,
                ask_qty=rng.randint(5, 30) * 100,
                profile=profile,
            )
        )(profiles.get(symbol, SymbolProfile(rng.uniform(20, 500), 900, 3.5, (35, 25, 16, 8, 16), (42, 19, 14, 8, 17))))
        for symbol in symbols
    }

    fieldnames = [
        "ts_exchange_ns",
        "ts_recv_ns",
        "venue",
        "symbol",
        "seq",
        "event_type",
        "side",
        "order_id",
        "price",
        "qty",
        "bid_px",
        "bid_qty",
        "ask_px",
        "ask_qty",
        "trade_id",
        "flags",
    ]

    args.output.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(
        prefix=f".{args.output.name}.",
        suffix=".tmp",
        dir=str(args.output.parent),
        text=True,
    )
    order_id = 10_000_000
    trade_id = 50_000_000
    ts_exchange_ns = args.start_ts_ns

    try:
        with os.fdopen(fd, "w", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=fieldnames)
            writer.writeheader()

            for row_index in range(1, args.rows + 1):
                phase = session_phase(row_index, args.rows)
                symbol_weights = [
                    max(1, books[symbol].profile.liquidity // 100)
                    for symbol in symbols
                ]
                book = books[rng.choices(symbols, weights=symbol_weights, k=1)[0]]
                random_walk_book(book, rng, tick_size, phase)

                if rng.random() < 0.018:
                    ts_exchange_ns += rng.randint(50, 500)
                elif rng.random() < 0.002:
                    ts_exchange_ns += rng.randint(250_000, 5_000_000)
                else:
                    ts_exchange_ns += rng.randint(500, 80_000)

                latency_ns = int(rng.lognormvariate(9.2, 0.75))
                if rng.random() < 0.003:
                    latency_ns += rng.randint(250_000, 4_000_000)
                ts_recv_ns = ts_exchange_ns + latency_ns

                venue = rng.choices(VENUES, weights=book.profile.venue_weights, k=1)[0]
                event_type = choose_event(row_index, args.snapshot_every, rng, book, phase)

                if event_type in {"ADD", "MODIFY", "CANCEL"}:
                    candidate_side = rng.choice(("BID", "ASK"))
                    chosen_order_id, order_id = choose_order_id(
                        book, candidate_side, event_type, order_id, rng
                    )
                else:
                    chosen_order_id = 0
                if event_type == "TRADE":
                    trade_id += 1

                writer.writerow(
                    make_row(
                        row_index=row_index,
                        book=book,
                        event_type=event_type,
                        venue=venue,
                        ts_exchange_ns=ts_exchange_ns,
                        ts_recv_ns=ts_recv_ns,
                        order_id=chosen_order_id,
                        trade_id=trade_id,
                        rng=rng,
                        tick_size=tick_size,
                        phase=phase,
                        forced_side=candidate_side if event_type in {"ADD", "MODIFY", "CANCEL"} else None,
                    )
                )
                if rng.random() > 0.0004:
                    book.sequence += 1
                elif rng.random() < 0.5:
                    book.sequence += 2

        os.replace(tmp_name, args.output)
    except Exception:
        try:
            os.unlink(tmp_name)
        except FileNotFoundError:
            pass
        raise

    print(f"wrote {args.rows} rows to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
