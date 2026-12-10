#include "exchange/protocol.hpp"

#include <cstring>

#include "exchange/wire.hpp"

namespace obx {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;

void put_header(u8* out, std::size_t len, u8 type) {
  std::memset(out, 0, len);  // reserved fields are zero
  store_le<u16>(out, static_cast<u16>(len));
  out[2] = type;
  out[3] = kVersion;
}

// Common 20-byte prefix of exchange -> participant TCP messages.
void put_out_prefix(u8* out, std::size_t len, u8 type, u64 seq, u64 ts) {
  put_header(out, len, type);
  store_le<u64>(out + 4, seq);
  store_le<u64>(out + 12, ts);
}

std::size_t expected_client_size(u8 type) {
  switch (type) {
    case kLogon: return kLogonSize;
    case kLogout: return kLogoutSize;
    case kNewOrder: return kNewOrderSize;
    case kCancel: return kCancelSize;
    case kModify: return kModifySize;
  }
  return 0;
}

std::size_t expected_exchange_size(u8 type) {
  switch (type) {
    case kLogonResponse: return kLogonResponseSize;
    case kAck: return kAckSize;
    case kReject: return kRejectSize;
    case kFill: return kFillSize;
    case kCancelAck: return kCancelAckSize;
  }
  return 0;
}

std::size_t expected_md_size(u8 type) {
  switch (type) {
    case kMdTrade: return kMdTradeSize;
    case kMdBookUpdate: return kMdBookUpdateSize;
  }
  return 0;
}

// Shared header checks. Returns None when [p, p+len) holds a full message of
// a type known to `size_of`.
template <class SizeOf>
DecodeError check_header(const u8* p, std::size_t n, SizeOf size_of, std::size_t& len) {
  if (n < kHeaderSize) return DecodeError::NeedMore;
  len = load_le<u16>(p);
  const u8 type = p[2];
  const std::size_t want = size_of(type);
  if (want == 0) return DecodeError::UnknownType;
  if (p[3] != kVersion) return DecodeError::BadVersion;
  if (len != want) return DecodeError::BadLength;
  if (n < len) return DecodeError::NeedMore;
  return DecodeError::None;
}

}  // namespace

const char* to_string(DecodeError e) {
  switch (e) {
    case DecodeError::None: return "None";
    case DecodeError::NeedMore: return "NeedMore";
    case DecodeError::BadLength: return "BadLength";
    case DecodeError::UnknownType: return "UnknownType";
    case DecodeError::BadVersion: return "BadVersion";
  }
  return "?";
}

// ---------------------------------------------------------- encode

std::size_t encode(const ClientMsg& msg, u8* out) {
  struct V {
    u8* o;
    std::size_t operator()(const Logon& m) const {
      put_header(o, kLogonSize, kLogon);
      store_le<u32>(o + 4, m.session_id);
      return kLogonSize;
    }
    std::size_t operator()(const Logout&) const {
      put_header(o, kLogoutSize, kLogout);
      return kLogoutSize;
    }
    std::size_t operator()(const NewOrder& m) const {
      put_header(o, kNewOrderSize, kNewOrder);
      store_le<u64>(o + 4, m.client_seq);
      store_le<u64>(o + 12, m.client_order_id);
      store_le<i64>(o + 20, m.price);
      store_le<u32>(o + 28, m.qty);
      o[32] = m.side;
      o[33] = m.ord_type;
      o[34] = m.tif;
      return kNewOrderSize;
    }
    std::size_t operator()(const Cancel& m) const {
      put_header(o, kCancelSize, kCancel);
      store_le<u64>(o + 4, m.client_seq);
      store_le<u64>(o + 12, m.client_order_id);
      return kCancelSize;
    }
    std::size_t operator()(const Modify& m) const {
      put_header(o, kModifySize, kModify);
      store_le<u64>(o + 4, m.client_seq);
      store_le<u64>(o + 12, m.client_order_id);
      store_le<i64>(o + 20, m.new_price);
      store_le<u32>(o + 28, m.new_qty);
      return kModifySize;
    }
  };
  return std::visit(V{out}, msg);
}

std::size_t encode(const ExchangeMsg& msg, u8* out) {
  struct V {
    u8* o;
    std::size_t operator()(const LogonResponse& m) const {
      put_out_prefix(o, kLogonResponseSize, kLogonResponse, m.exchange_seq, m.exchange_ts);
      store_le<u32>(o + 20, m.session_id);
      o[24] = m.status;
      return kLogonResponseSize;
    }
    std::size_t operator()(const Ack& m) const {
      put_out_prefix(o, kAckSize, kAck, m.exchange_seq, m.exchange_ts);
      store_le<u64>(o + 20, m.client_seq);
      store_le<u64>(o + 28, m.client_order_id);
      store_le<u64>(o + 36, m.exchange_order_id);
      store_le<i64>(o + 44, m.price);
      store_le<u32>(o + 52, m.leaves_qty);
      o[56] = m.ack_type;
      o[57] = m.side;
      return kAckSize;
    }
    std::size_t operator()(const Reject& m) const {
      put_out_prefix(o, kRejectSize, kReject, m.exchange_seq, m.exchange_ts);
      store_le<u64>(o + 20, m.client_seq);
      store_le<u64>(o + 28, m.client_order_id);
      o[36] = m.reason;
      o[37] = m.ref_msg_type;
      return kRejectSize;
    }
    std::size_t operator()(const Fill& m) const {
      put_out_prefix(o, kFillSize, kFill, m.exchange_seq, m.exchange_ts);
      store_le<u64>(o + 20, m.client_order_id);
      store_le<u64>(o + 28, m.exchange_order_id);
      store_le<u64>(o + 36, m.match_id);
      store_le<i64>(o + 44, m.price);
      store_le<u32>(o + 52, m.qty);
      store_le<u32>(o + 56, m.leaves_qty);
      o[60] = m.side;
      o[61] = m.liquidity;
      return kFillSize;
    }
    std::size_t operator()(const CancelAck& m) const {
      put_out_prefix(o, kCancelAckSize, kCancelAck, m.exchange_seq, m.exchange_ts);
      store_le<u64>(o + 20, m.client_seq);
      store_le<u64>(o + 28, m.client_order_id);
      store_le<u64>(o + 36, m.exchange_order_id);
      store_le<u32>(o + 44, m.canceled_qty);
      o[48] = m.reason;
      return kCancelAckSize;
    }
  };
  return std::visit(V{out}, msg);
}

std::size_t encode(const MdMsg& msg, u8* out) {
  struct V {
    u8* o;
    std::size_t operator()(const MdTrade& m) const {
      put_header(o, kMdTradeSize, kMdTrade);
      store_le<u64>(o + 4, m.exchange_ts);
      store_le<u64>(o + 12, m.match_id);
      store_le<i64>(o + 20, m.price);
      store_le<u32>(o + 28, m.qty);
      o[32] = m.aggressor_side;
      return kMdTradeSize;
    }
    std::size_t operator()(const MdBookUpdate& m) const {
      put_header(o, kMdBookUpdateSize, kMdBookUpdate);
      store_le<u64>(o + 4, m.exchange_ts);
      store_le<i64>(o + 12, m.price);
      store_le<u64>(o + 20, m.level_qty);
      o[28] = m.side;
      return kMdBookUpdateSize;
    }
  };
  return std::visit(V{out}, msg);
}

std::size_t encode_subscription(u8 type, u8* out) {
  put_header(out, kSubscribeSize, type);
  return kSubscribeSize;
}

void append(std::vector<u8>& buf, const ClientMsg& m) {
  u8 tmp[kMaxMessageSize];
  const std::size_t n = encode(m, tmp);
  buf.insert(buf.end(), tmp, tmp + n);
}

void append(std::vector<u8>& buf, const ExchangeMsg& m) {
  u8 tmp[kMaxMessageSize];
  const std::size_t n = encode(m, tmp);
  buf.insert(buf.end(), tmp, tmp + n);
}

// ---------------------------------------------------------- decode

DecodeError decode_client(const u8* p, std::size_t n, ClientMsg& out, std::size_t& consumed) {
  std::size_t len = 0;
  const DecodeError e = check_header(p, n, expected_client_size, len);
  if (e != DecodeError::None) return e;
  switch (p[2]) {
    case kLogon: out = Logon{load_le<u32>(p + 4)}; break;
    case kLogout: out = Logout{}; break;
    case kNewOrder: {
      NewOrder m;
      m.client_seq = load_le<u64>(p + 4);
      m.client_order_id = load_le<u64>(p + 12);
      m.price = load_le<i64>(p + 20);
      m.qty = load_le<u32>(p + 28);
      m.side = p[32];
      m.ord_type = p[33];
      m.tif = p[34];
      out = m;
      break;
    }
    case kCancel: out = Cancel{load_le<u64>(p + 4), load_le<u64>(p + 12)}; break;
    case kModify: {
      Modify m;
      m.client_seq = load_le<u64>(p + 4);
      m.client_order_id = load_le<u64>(p + 12);
      m.new_price = load_le<i64>(p + 20);
      m.new_qty = load_le<u32>(p + 28);
      out = m;
      break;
    }
  }
  consumed = len;
  return DecodeError::None;
}

DecodeError decode_exchange(const u8* p, std::size_t n, ExchangeMsg& out, std::size_t& consumed) {
  std::size_t len = 0;
  const DecodeError e = check_header(p, n, expected_exchange_size, len);
  if (e != DecodeError::None) return e;
  const u64 seq = load_le<u64>(p + 4);
  const u64 ts = load_le<u64>(p + 12);
  switch (p[2]) {
    case kLogonResponse: {
      LogonResponse m{seq, ts};
      m.session_id = load_le<u32>(p + 20);
      m.status = p[24];
      out = m;
      break;
    }
    case kAck: {
      Ack m{seq, ts};
      m.client_seq = load_le<u64>(p + 20);
      m.client_order_id = load_le<u64>(p + 28);
      m.exchange_order_id = load_le<u64>(p + 36);
      m.price = load_le<i64>(p + 44);
      m.leaves_qty = load_le<u32>(p + 52);
      m.ack_type = p[56];
      m.side = p[57];
      out = m;
      break;
    }
    case kReject: {
      Reject m{seq, ts};
      m.client_seq = load_le<u64>(p + 20);
      m.client_order_id = load_le<u64>(p + 28);
      m.reason = p[36];
      m.ref_msg_type = p[37];
      out = m;
      break;
    }
    case kFill: {
      Fill m{seq, ts};
      m.client_order_id = load_le<u64>(p + 20);
      m.exchange_order_id = load_le<u64>(p + 28);
      m.match_id = load_le<u64>(p + 36);
      m.price = load_le<i64>(p + 44);
      m.qty = load_le<u32>(p + 52);
      m.leaves_qty = load_le<u32>(p + 56);
      m.side = p[60];
      m.liquidity = p[61];
      out = m;
      break;
    }
    case kCancelAck: {
      CancelAck m{seq, ts};
      m.client_seq = load_le<u64>(p + 20);
      m.client_order_id = load_le<u64>(p + 28);
      m.exchange_order_id = load_le<u64>(p + 36);
      m.canceled_qty = load_le<u32>(p + 44);
      m.reason = p[48];
      out = m;
      break;
    }
  }
  consumed = len;
  return DecodeError::None;
}

// ---------------------------------------------------------- FrameReader

u8* FrameReader::prepare(std::size_t n) {
  if (begin_ == end_) begin_ = end_ = 0;
  if (begin_ > 0 && buf_.size() - end_ < n) {
    // Slide unread bytes to the front before growing.
    std::memmove(buf_.data(), buf_.data() + begin_, end_ - begin_);
    end_ -= begin_;
    begin_ = 0;
  }
  if (buf_.size() - end_ < n) buf_.resize(end_ + n);
  return buf_.data() + end_;
}

void FrameReader::feed(const u8* p, std::size_t n) {
  std::memcpy(prepare(n), p, n);
  commit(n);
}

template <class Msg, class Fn>
DecodeError FrameReader::next(Msg& out, Fn decode) {
  std::size_t consumed = 0;
  const DecodeError e = decode(buf_.data() + begin_, end_ - begin_, out, consumed);
  if (e == DecodeError::None) begin_ += consumed;
  return e;
}

DecodeError FrameReader::next_client(ClientMsg& out) { return next(out, decode_client); }
DecodeError FrameReader::next_exchange(ExchangeMsg& out) { return next(out, decode_exchange); }

// ---------------------------------------------------------- market data

void MdPacketBuilder::begin(u64 feed_seq) {
  std::memset(buf_, 0, kMdPacketHeaderSize);
  store_le<u64>(buf_, feed_seq);
  size_ = kMdPacketHeaderSize;
  count_ = 0;
}

bool MdPacketBuilder::add(const MdMsg& m) {
  const std::size_t need = std::holds_alternative<MdTrade>(m) ? kMdTradeSize : kMdBookUpdateSize;
  if (size_ + need > kMaxMdPacketSize) return false;
  size_ += encode(m, buf_ + size_);
  ++count_;
  store_le<u16>(buf_ + 8, count_);
  return true;
}

bool parse_md_packet(const u8* p, std::size_t n, MdPacketHeader& header, std::vector<MdMsg>& msgs) {
  msgs.clear();
  if (n < kMdPacketHeaderSize) return false;
  header.feed_seq = load_le<u64>(p);
  header.count = load_le<u16>(p + 8);
  std::size_t off = kMdPacketHeaderSize;
  for (u16 i = 0; i < header.count; ++i) {
    std::size_t len = 0;
    if (check_header(p + off, n - off, expected_md_size, len) != DecodeError::None) return false;
    const u8* q = p + off;
    if (q[2] == kMdTrade) {
      MdTrade t;
      t.exchange_ts = load_le<u64>(q + 4);
      t.match_id = load_le<u64>(q + 12);
      t.price = load_le<i64>(q + 20);
      t.qty = load_le<u32>(q + 28);
      t.aggressor_side = q[32];
      msgs.push_back(t);
    } else {
      MdBookUpdate b;
      b.exchange_ts = load_le<u64>(q + 4);
      b.price = load_le<i64>(q + 12);
      b.level_qty = load_le<u64>(q + 20);
      b.side = q[28];
      msgs.push_back(b);
    }
    off += len;
  }
  return off == n;
}

}  // namespace obx
