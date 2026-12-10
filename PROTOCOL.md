# OBX Exchange Interface Specification

Version 1 · Single instrument · Order entry over TCP, market data over UDP

This document is the public interface of the OBX test exchange. It describes the messages, the order types and the matching rules that participants can rely on. It does not describe the exchange's internal implementation.

---

## 1. Overview

| Channel | Transport | Default endpoint | Direction |
|---|---|---|---|
| Order entry | TCP | `127.0.0.1:9001` | Bidirectional, one session per connection |
| Market data | UDP (unicast) | `127.0.0.1:9002` | Exchange → subscriber, after a Subscribe datagram |

- One instrument is traded. Prices are integer ticks.
- The exchange runs a continuous limit order book with price-time priority (section 5).
- Every message sent by the exchange carries an exchange timestamp (section 2.3).

## 2. Conventions

### 2.1 Encoding

- All integers are **little-endian**. Signed integers are two's complement.
- Messages are fixed-length per type. There is no padding between fields beyond the `reserved` fields shown in the layouts. Reserved fields must be sent as zero and must be ignored on receipt.
- Every message starts with the same 4-byte header:

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0 | 2 | `length` | u16 | Total message length in bytes, including this header |
| 2 | 1 | `msg_type` | u8 | ASCII character code, listed per message |
| 3 | 1 | `version` | u8 | Always `1` |

On TCP, messages are sent back to back. A receiver frames the stream by reading `length`. On UDP, messages are packed inside a packet (section 7).

### 2.2 Enumerations

| Field | Values |
|---|---|
| `side` | `1` = Buy, `2` = Sell |
| `ord_type` | `1` = Limit, `2` = Market |
| `tif` | `1` = GTC (good till cancel), `2` = IOC (immediate or cancel), `3` = FOK (fill or kill) |
| `liquidity` | `1` = Added (resting order was filled), `2` = Removed (incoming order traded on arrival) |

### 2.3 Timestamps

`exchange_ts` is a u64 count of nanoseconds since the Unix epoch (UTC), taken from the exchange's clock.

- For acknowledgements, fills, cancel acknowledgements and market data, it is the time the matching engine processed the event.
- For rejects of messages that never reached the matching engine (sequence, format and session errors), it is the time the gateway generated the reject.

The resolution of `exchange_ts` depends on the host platform and may be coarser than 1 ns. Participants should not assume that two events with the same `exchange_ts` happened at the same time, or that the order of their timestamps gives their processing order. The exchange sequence numbers give the order.

### 2.4 Identifiers

| Identifier | Type | Assigned by | Scope |
|---|---|---|---|
| `session_id` | u32 | Participant, in Logon | Unique among sessions logged on at the same time |
| `client_seq` | u64 | Participant | Per session, starts at 1 |
| `client_order_id` | u64 | Participant | Unique per session, for the whole session: the ID of an accepted order cannot be reused, even after the order ends. The ID of a *rejected* NewOrder is not consumed and may be sent again |
| `exchange_seq` | u64 | Exchange | Per session, starts at 1, increments on every message the exchange sends on that session |
| `exchange_order_id` | u64 | Exchange | Unique for the life of the exchange process |
| `match_id` | u64 | Exchange | Unique per trade. The same `match_id` appears on both counterparties' fills and on the market data trade |
| `feed_seq` | u64 | Exchange | Market data message sequence, starts at 1 |

## 3. Session lifecycle (TCP)

1. Connect to the order entry port.
2. Send **Logon** as the first message. The exchange answers with **LogonResponse**.
   - `status = 0`: logged on. The next `client_seq` the exchange expects is 1.
   - Any other status: the exchange sends LogonResponse and then closes the connection.
3. Send order messages (section 4). Each must carry `client_seq` equal to the previous accepted value plus 1.
4. End the session with **Logout**, or by closing the connection.

**Cancel on disconnect.** When a session ends for any reason, all of its resting orders are cancelled. No CancelAck is delivered, because the session no longer exists. The cancellations are visible on market data.

**Sequence errors.** A message whose `client_seq` is not the expected value is rejected (`reason = 6`) and not processed. The expected value does not advance.

**Framing errors.** If a message has an unknown `msg_type`, an unsupported `version`, or a `length` that does not match its type, the exchange closes the connection, because it cannot reliably find the start of the next message.

Sending order messages before a successful Logon gets `reason = 7` rejects. A second Logon on a logged-on session also gets a reject (`reason = 9`).

There are no heartbeats on the order entry channel.

## 4. Order entry messages

### 4.1 Participant → exchange

#### Logon (`'L'`, 12 bytes)

| Offset | Size | Field | Type |
|---|---|---|---|
| 0 | 4 | header | `length = 12`, `msg_type = 'L'` |
| 4 | 4 | `session_id` | u32, non-zero |
| 8 | 4 | reserved | u32 |

#### Logout (`'Q'`, 4 bytes)

Header only. The exchange closes the connection after processing it. Earlier messages on the session are processed first.

#### NewOrder (`'O'`, 36 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0 | 4 | header | | `length = 36`, `msg_type = 'O'` |
| 4 | 8 | `client_seq` | u64 | |
| 12 | 8 | `client_order_id` | u64 | |
| 20 | 8 | `price` | i64 | Ticks. Ignored for market orders |
| 28 | 4 | `qty` | u32 | 1 to 1,000,000 |
| 32 | 1 | `side` | u8 | |
| 33 | 1 | `ord_type` | u8 | |
| 34 | 1 | `tif` | u8 | Ignored for market orders, which are always IOC |
| 35 | 1 | reserved | u8 | |

#### Cancel (`'X'`, 20 bytes)

| Offset | Size | Field | Type |
|---|---|---|---|
| 0 | 4 | header | `length = 20`, `msg_type = 'X'` |
| 4 | 8 | `client_seq` | u64 |
| 12 | 8 | `client_order_id` | u64, the order to cancel |

#### Modify (`'M'`, 32 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0 | 4 | header | | `length = 32`, `msg_type = 'M'` |
| 4 | 8 | `client_seq` | u64 | |
| 12 | 8 | `client_order_id` | u64 | The order to modify |
| 20 | 8 | `new_price` | i64 | |
| 28 | 4 | `new_qty` | u32 | `0` cancels the order |

### 4.2 Exchange → participant

Every exchange message on order entry starts with the same 20-byte prefix:

| Offset | Size | Field | Type |
|---|---|---|---|
| 0 | 4 | header | |
| 4 | 8 | `exchange_seq` | u64 |
| 12 | 8 | `exchange_ts` | u64 |

#### LogonResponse (`'G'`, 28 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 20 | 4 | `session_id` | u32 | Echoed from Logon |
| 24 | 1 | `status` | u8 | `0` = OK, `1` = session ID already logged on, `2` = invalid session ID |
| 25 | 3 | reserved | | |

#### Ack (`'A'`, 60 bytes)

Sent when a NewOrder or Modify is accepted.

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 20 | 8 | `client_seq` | u64 | Of the acknowledged message |
| 28 | 8 | `client_order_id` | u64 | |
| 36 | 8 | `exchange_order_id` | u64 | Unchanged by a Modify |
| 44 | 8 | `price` | i64 | The order's limit price. `0` for market orders |
| 52 | 4 | `leaves_qty` | u32 | Quantity resting on the book after any immediate execution. Always `0` for IOC, FOK and market orders |
| 56 | 1 | `ack_type` | u8 | `1` = New, `2` = Modify |
| 57 | 1 | `side` | u8 | |
| 58 | 2 | reserved | | |

#### Reject (`'J'`, 40 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 20 | 8 | `client_seq` | u64 | Of the rejected message |
| 28 | 8 | `client_order_id` | u64 | From the rejected message (`0` if it had none) |
| 36 | 1 | `reason` | u8 | See table |
| 37 | 1 | `ref_msg_type` | u8 | `msg_type` of the rejected message |
| 38 | 2 | reserved | | |

| `reason` | Meaning |
|---|---|
| 1 | Invalid quantity (zero or above the maximum) |
| 2 | Invalid price (outside the price band, section 5.1) |
| 3 | Duplicate `client_order_id` for this session |
| 4 | Unknown order: never existed, already fully filled, or already cancelled |
| 5 | FOK order could not be filled in full. Nothing was executed |
| 6 | Unexpected `client_seq` |
| 7 | Not logged on |
| 8 | Invalid enumeration value (`side`, `ord_type` or `tif`) |
| 9 | Already logged on |
| 99 | Rejected by the exchange for a reason not listed above |

#### Fill (`'F'`, 64 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 20 | 8 | `client_order_id` | u64 | |
| 28 | 8 | `exchange_order_id` | u64 | |
| 36 | 8 | `match_id` | u64 | |
| 44 | 8 | `price` | i64 | Execution price |
| 52 | 4 | `qty` | u32 | Executed quantity |
| 56 | 4 | `leaves_qty` | u32 | The order's open quantity after this fill (original quantity minus everything filled so far). For an IOC or market order this can be non-zero on its last fill: the remainder is then cancelled without a separate message, as the Ack's `leaves_qty = 0` already said |
| 60 | 1 | `side` | u8 | Side of this participant's order |
| 61 | 1 | `liquidity` | u8 | |
| 62 | 2 | reserved | | |

#### CancelAck (`'C'`, 52 bytes)

Sent when a Cancel, or a Modify with `new_qty = 0`, removes an order.

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 20 | 8 | `client_seq` | u64 | |
| 28 | 8 | `client_order_id` | u64 | |
| 36 | 8 | `exchange_order_id` | u64 | |
| 44 | 4 | `canceled_qty` | u32 | Quantity removed from the book |
| 48 | 1 | `reason` | u8 | `1` = requested by participant |
| 49 | 3 | reserved | | |

### 4.3 Message order for one request

- **NewOrder that trades on arrival:** Ack, then one Fill per execution (`liquidity = 2`), in execution order. Each resting counterparty receives a Fill with `liquidity = 1`.
- **NewOrder that is IOC or market:** any unfilled remainder is cancelled without a separate message. Ack has `leaves_qty = 0`.
- **FOK that cannot fill in full:** Reject with `reason = 5`. Nothing executes.
- **Modify that crosses the spread:** Ack (`ack_type = 2`), then Fills as for a new order.
- **Cancel of an order that has already filled:** Reject with `reason = 4`.

Self-trades are allowed. A session that trades with itself receives both Fills.

## 5. Matching rules

### 5.1 Instrument parameters

| Parameter | Value |
|---|---|
| Price band | 1 to 65,535 ticks inclusive |
| Quantity | 1 to 1,000,000 per order |

### 5.2 Priority and execution

- Orders are matched by **price-time priority**. A better price always matches first. At the same price, the order that has rested longer matches first.
- Time priority is determined by when the matching engine processes the order.
- An incoming order trades against resting orders at the **resting order's price**. It can sweep several price levels, up to its limit price.
- A GTC limit order rests any remainder. IOC and market orders cancel any remainder. FOK orders execute in full immediately or are rejected.

### 5.3 Modify

- A quantity **decrease** at the **same price** keeps the order's time priority.
- A price change, or a quantity increase, is treated as cancel-and-replace. The order loses time priority and may trade if its new price crosses the spread.
- `new_qty = 0` cancels the order.
- A Modify keeps the `client_order_id` and `exchange_order_id`.

## 6. Market data subscription

1. Send a **Subscribe** datagram to the market data port. The exchange starts sending market data to the datagram's source address and port.
2. Send **Unsubscribe** from the same address and port to stop.

Subscribe (`'S'`, 8 bytes) and Unsubscribe (`'U'`, 8 bytes) share one layout:

| Offset | Size | Field | Type |
|---|---|---|---|
| 0 | 4 | header | `length = 8` |
| 4 | 4 | reserved | u32 |

The exchange supports up to 16 subscribers. Subscriptions do not survive an exchange restart. Market data starts with the next published event. There is no initial snapshot, so a subscriber that joins after trading has started does not see the existing book. Subscribe before trading begins.

## 7. Market data packets

Each UDP datagram has a 16-byte header followed by `count` messages:

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0 | 8 | `feed_seq` | u64 | Sequence number of the first message in the packet |
| 8 | 2 | `count` | u16 | Number of messages. `0` = heartbeat |
| 10 | 2 | reserved | | |
| 12 | 4 | reserved | | |

- Message `i` (counting from 0) in a packet has sequence number `feed_seq + i`.
- All messages caused by one matching event are in the same packet. Packets are at most 1,400 bytes.
- When no events have been published for 1 second, the exchange sends a heartbeat packet: `count = 0`, `feed_seq` = the next sequence number to be used.
- **Gap detection:** a subscriber that receives `feed_seq` higher than it expects has missed messages. The exchange does not retransmit. After a gap, the subscriber should treat its book as unreliable.

### 7.1 Trade (`'T'`, 36 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0 | 4 | header | | |
| 4 | 8 | `exchange_ts` | u64 | |
| 12 | 8 | `match_id` | u64 | |
| 20 | 8 | `price` | i64 | |
| 28 | 4 | `qty` | u32 | |
| 32 | 1 | `aggressor_side` | u8 | Side of the incoming order |
| 33 | 3 | reserved | | |

### 7.2 BookUpdate (`'B'`, 32 bytes)

Aggregated quantity at one price level after an event (market by price).

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0 | 4 | header | | |
| 4 | 8 | `exchange_ts` | u64 | |
| 12 | 8 | `price` | i64 | |
| 20 | 8 | `level_qty` | u64 | Total resting quantity at this price and side. `0` = level removed |
| 28 | 1 | `side` | u8 | |
| 29 | 3 | reserved | | |

For one event, Trade messages come before BookUpdate messages. A BookUpdate is sent for every price level whose quantity changed.
