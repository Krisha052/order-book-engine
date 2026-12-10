#pragma once

// OBX wire protocol, version 1. Layouts are specified in PROTOCOL.md; the
// offsets in protocol.cpp follow its tables field by field.

#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

namespace obx {

inline constexpr std::uint8_t kVersion = 1;
inline constexpr std::size_t kHeaderSize = 4;
inline constexpr std::size_t kMaxMessageSize = 64;     // largest message (Fill)
inline constexpr std::size_t kMaxMdPacketSize = 1400;  // PROTOCOL.md section 7
inline constexpr std::size_t kMdPacketHeaderSize = 16;

enum MsgType : std::uint8_t {
  // participant -> exchange (TCP)
  kLogon = 'L',
  kLogout = 'Q',
  kNewOrder = 'O',
  kCancel = 'X',
  kModify = 'M',
  // exchange -> participant (TCP)
  kLogonResponse = 'G',
  kAck = 'A',
  kReject = 'J',
  kFill = 'F',
  kCancelAck = 'C',
  // market data (UDP)
  kMdTrade = 'T',
  kMdBookUpdate = 'B',
  kSubscribe = 'S',
  kUnsubscribe = 'U',
};

// Message sizes, including the 4-byte header.
inline constexpr std::size_t kLogonSize = 12;
inline constexpr std::size_t kLogoutSize = 4;
inline constexpr std::size_t kNewOrderSize = 36;
inline constexpr std::size_t kCancelSize = 20;
inline constexpr std::size_t kModifySize = 32;
inline constexpr std::size_t kLogonResponseSize = 28;
inline constexpr std::size_t kAckSize = 60;
inline constexpr std::size_t kRejectSize = 40;
inline constexpr std::size_t kFillSize = 64;
inline constexpr std::size_t kCancelAckSize = 52;
inline constexpr std::size_t kMdTradeSize = 36;
inline constexpr std::size_t kMdBookUpdateSize = 32;
inline constexpr std::size_t kSubscribeSize = 8;

namespace side {
inline constexpr std::uint8_t kBuy = 1, kSell = 2;
}
namespace ord_type {
inline constexpr std::uint8_t kLimit = 1, kMarket = 2;
}
namespace tif {
inline constexpr std::uint8_t kGTC = 1, kIOC = 2, kFOK = 3;
}
namespace liquidity {
inline constexpr std::uint8_t kAdded = 1, kRemoved = 2;
}
namespace ack_type {
inline constexpr std::uint8_t kNew = 1, kModify = 2;
}
namespace logon_status {
inline constexpr std::uint8_t kOk = 0, kDuplicate = 1, kInvalid = 2;
}
namespace reject_reason {
inline constexpr std::uint8_t kInvalidQty = 1, kInvalidPrice = 2, kDuplicateClientOrderId = 3,
                              kUnknownOrder = 4, kFokUnfillable = 5, kBadSequence = 6,
                              kNotLoggedOn = 7, kInvalidEnum = 8, kAlreadyLoggedOn = 9,
                              kOther = 99;
}

// ---------------------------------------------------------- participant -> exchange

struct Logon {
  std::uint32_t session_id = 0;
  bool operator==(const Logon&) const = default;
};
struct Logout {
  bool operator==(const Logout&) const = default;
};
struct NewOrder {
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::int64_t price = 0;
  std::uint32_t qty = 0;
  std::uint8_t side = 0;
  std::uint8_t ord_type = 0;
  std::uint8_t tif = 0;
  bool operator==(const NewOrder&) const = default;
};
struct Cancel {
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  bool operator==(const Cancel&) const = default;
};
struct Modify {
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::int64_t new_price = 0;
  std::uint32_t new_qty = 0;
  bool operator==(const Modify&) const = default;
};
using ClientMsg = std::variant<Logon, Logout, NewOrder, Cancel, Modify>;

// ---------------------------------------------------------- exchange -> participant

struct LogonResponse {
  std::uint64_t exchange_seq = 0;
  std::uint64_t exchange_ts = 0;
  std::uint32_t session_id = 0;
  std::uint8_t status = 0;
  bool operator==(const LogonResponse&) const = default;
};
struct Ack {
  std::uint64_t exchange_seq = 0;
  std::uint64_t exchange_ts = 0;
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::uint64_t exchange_order_id = 0;
  std::int64_t price = 0;
  std::uint32_t leaves_qty = 0;
  std::uint8_t ack_type = 0;
  std::uint8_t side = 0;
  bool operator==(const Ack&) const = default;
};
struct Reject {
  std::uint64_t exchange_seq = 0;
  std::uint64_t exchange_ts = 0;
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::uint8_t reason = 0;
  std::uint8_t ref_msg_type = 0;
  bool operator==(const Reject&) const = default;
};
struct Fill {
  std::uint64_t exchange_seq = 0;
  std::uint64_t exchange_ts = 0;
  std::uint64_t client_order_id = 0;
  std::uint64_t exchange_order_id = 0;
  std::uint64_t match_id = 0;
  std::int64_t price = 0;
  std::uint32_t qty = 0;
  std::uint32_t leaves_qty = 0;
  std::uint8_t side = 0;
  std::uint8_t liquidity = 0;
  bool operator==(const Fill&) const = default;
};
struct CancelAck {
  std::uint64_t exchange_seq = 0;
  std::uint64_t exchange_ts = 0;
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::uint64_t exchange_order_id = 0;
  std::uint32_t canceled_qty = 0;
  std::uint8_t reason = 0;
  bool operator==(const CancelAck&) const = default;
};
using ExchangeMsg = std::variant<LogonResponse, Ack, Reject, Fill, CancelAck>;

// ---------------------------------------------------------- market data

struct MdTrade {
  std::uint64_t exchange_ts = 0;
  std::uint64_t match_id = 0;
  std::int64_t price = 0;
  std::uint32_t qty = 0;
  std::uint8_t aggressor_side = 0;
  bool operator==(const MdTrade&) const = default;
};
struct MdBookUpdate {
  std::uint64_t exchange_ts = 0;
  std::int64_t price = 0;
  std::uint64_t level_qty = 0;
  std::uint8_t side = 0;
  bool operator==(const MdBookUpdate&) const = default;
};
using MdMsg = std::variant<MdTrade, MdBookUpdate>;

struct MdPacketHeader {
  std::uint64_t feed_seq = 0;
  std::uint16_t count = 0;
  bool operator==(const MdPacketHeader&) const = default;
};

// ---------------------------------------------------------- encode

// Each encoder writes exactly the message's size into `out` (which must have
// room for kMaxMessageSize bytes) and returns the number of bytes written.
std::size_t encode(const ClientMsg& m, std::uint8_t* out);
std::size_t encode(const ExchangeMsg& m, std::uint8_t* out);
std::size_t encode(const MdMsg& m, std::uint8_t* out);
// Subscribe/Unsubscribe datagrams (type is kSubscribe or kUnsubscribe).
std::size_t encode_subscription(std::uint8_t type, std::uint8_t* out);

// Convenience: append the encoded bytes to a vector.
void append(std::vector<std::uint8_t>& buf, const ClientMsg& m);
void append(std::vector<std::uint8_t>& buf, const ExchangeMsg& m);

// ---------------------------------------------------------- decode

enum class DecodeError : std::uint8_t {
  None,
  NeedMore,     // fewer bytes than the header says; not an error on a stream
  BadLength,    // length field does not match the message type
  UnknownType,  // type not valid in this direction
  BadVersion,
};
const char* to_string(DecodeError e);

// Decode one message from the start of [p, p+n). On success sets `out` and
// `consumed`. Direction matters: a client message type arriving where an
// exchange message is expected is UnknownType.
DecodeError decode_client(const std::uint8_t* p, std::size_t n, ClientMsg& out, std::size_t& consumed);
DecodeError decode_exchange(const std::uint8_t* p, std::size_t n, ExchangeMsg& out, std::size_t& consumed);

// Frames a TCP byte stream into messages. Bytes are appended as they arrive;
// next_*() returns one complete message at a time. Any error other than
// NeedMore is permanent: the stream cannot be resynchronized.
class FrameReader {
 public:
  // Returns a pointer to space for up to `n` new bytes; call commit() after
  // writing (e.g. read() straight into it).
  std::uint8_t* prepare(std::size_t n);
  void commit(std::size_t n) { end_ += n; }
  void feed(const std::uint8_t* p, std::size_t n);

  DecodeError next_client(ClientMsg& out);
  DecodeError next_exchange(ExchangeMsg& out);
  std::size_t buffered() const { return end_ - begin_; }

 private:
  template <class Msg, class Fn>
  DecodeError next(Msg& out, Fn decode);
  std::vector<std::uint8_t> buf_;
  std::size_t begin_ = 0;
  std::size_t end_ = 0;
};

// Builds one market data packet. add() returns false (and adds nothing) when
// the message would push the packet past kMaxMdPacketSize.
class MdPacketBuilder {
 public:
  void begin(std::uint64_t feed_seq);
  bool add(const MdMsg& m);
  std::uint16_t count() const { return count_; }
  const std::uint8_t* data() const { return buf_; }
  std::size_t size() const { return size_; }

 private:
  std::uint8_t buf_[kMaxMdPacketSize] = {};
  std::size_t size_ = 0;
  std::uint16_t count_ = 0;
};

// Parses a whole packet. Returns false if it is malformed.
bool parse_md_packet(const std::uint8_t* p, std::size_t n, MdPacketHeader& header,
                     std::vector<MdMsg>& msgs);

}  // namespace obx
