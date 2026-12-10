#pragma once

// What the probe records while it runs, and how it is written afterwards.
// Records are fixed-size structs in buffers allocated before the run; text
// is produced only after measurement ends. A full buffer never drops rows
// silently: it marks the run as failed.

#include <cstdint>
#include <string>
#include <vector>

#include "exchange/protocol.hpp"
#include "probe/schedule.hpp"

namespace probe {

struct SendRec {
  std::int64_t planned_ns = 0;  // absolute steady_clock ns; 0 for control messages
  std::int64_t t_pre = 0;       // steady_clock just before send()
  std::int64_t t_post = 0;      // steady_clock just after send() returned
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::int64_t price = 0;
  std::uint32_t qty = 0;
  std::int32_t trial = -1;  // -1 for Logon / Logout
  std::uint16_t session = 0;
  char msg_type = 0;  // 'L', 'Q', 'O', 'X', 'M'
};

struct RecvRec {
  std::int64_t t_recv = 0;  // steady_clock just after recv() returned
  std::uint64_t read_id = 0;
  std::uint16_t session = 0;
  obx::ExchangeMsg msg;
};

struct MdRec {
  std::int64_t t_recv = 0;
  std::uint64_t read_id = 0;
  std::uint64_t feed_seq = 0;  // sequence number of this message (packet feed_seq + index)
  bool heartbeat = false;      // a count = 0 packet; msg is unused
  obx::MdMsg msg;
};

struct ClockRec {
  std::int64_t steady_before = 0;
  std::uint64_t utc = 0;
  std::int64_t steady_after = 0;
};

// Fixed-capacity buffer: push() refuses (and counts) rows beyond capacity.
template <class T>
class RecordBuffer {
 public:
  explicit RecordBuffer(std::size_t capacity) { rows_.reserve(capacity); }
  bool push(const T& r) {
    if (rows_.size() == rows_.capacity()) {
      ++overflow_;
      return false;
    }
    rows_.push_back(r);
    return true;
  }
  const std::vector<T>& rows() const { return rows_; }
  std::size_t overflow() const { return overflow_; }

 private:
  std::vector<T> rows_;
  std::size_t overflow_ = 0;
};

struct RunInfo {
  std::string run_id;
  std::string experiment;
  std::string arm = "base";
  std::vector<std::uint32_t> session_ids;  // index -> wire session_id
  std::int64_t t0 = 0;                     // absolute steady ns of schedule offset 0
};

// orders.csv: sends and receives merged in time order (t_pre for sends,
// t_recv for receives). Received messages are matched to their trial by
// (session, client_order_id). Returns false on I/O error.
bool write_orders_csv(const std::string& path, const RunInfo& info, const std::vector<Action>& schedule,
                      const std::vector<SendRec>& sends, const std::vector<RecvRec>& recvs);
bool write_md_csv(const std::string& path, const std::vector<MdRec>& md);
bool write_schedule_csv(const std::string& path, const RunInfo& info, const std::vector<Action>& schedule);
bool write_clock_csv(const std::string& path, const std::vector<ClockRec>& clock);

// The header line of orders.csv, exposed for tests and documentation.
const char* orders_csv_header();

}  // namespace probe
