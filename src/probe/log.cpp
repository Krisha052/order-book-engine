#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <map>
#include <memory>
#include <string>

#include "probe/records.hpp"

namespace probe {

namespace {

struct FileCloser {
  void operator()(std::FILE* f) const {
    if (f) std::fclose(f);
  }
};
using File = std::unique_ptr<std::FILE, FileCloser>;

// Builds one CSV row; empty() writes an empty field.
class Row {
 public:
  Row& s(const std::string& v) { return sep().append(v); }
  Row& c(char v) { return sep().append(std::string(1, v)); }
  Row& u(std::uint64_t v) { return sep().append(std::to_string(v)); }
  Row& i(std::int64_t v) { return sep().append(std::to_string(v)); }
  Row& empty() { return sep(); }
  const std::string& str() const { return buf_; }
  void clear() {
    buf_.clear();
    first_ = true;
  }

 private:
  Row& sep() {
    if (!first_) buf_ += ',';
    first_ = false;
    return *this;
  }
  Row& append(const std::string& v) {
    buf_ += v;
    return *this;
  }
  std::string buf_;
  bool first_ = true;
};

std::uint32_t wire_session(const RunInfo& info, std::uint16_t idx) {
  return idx < info.session_ids.size() ? info.session_ids[idx] : 0;
}

}  // namespace

const char* orders_csv_header() {
  return "run_id,experiment,trial,arm,session_id,dir,msg_type,client_seq,client_order_id,price,qty,"
         "exchange_seq,exchange_ts_ns,exchange_order_id,match_id,leaves_qty,reason,ack_type,"
         "planned_ns,t_pre_ns,t_post_ns,t_recv_ns,read_id";
}

bool write_orders_csv(const std::string& path, const RunInfo& info, const std::vector<Action>& schedule,
                      const std::vector<SendRec>& sends, const std::vector<RecvRec>& recvs) {
  File f(std::fopen(path.c_str(), "w"));
  if (!f) return false;
  std::fprintf(f.get(), "%s\n", orders_csv_header());

  std::map<std::pair<std::uint16_t, std::uint64_t>, std::uint32_t> trial_of;
  for (const Action& a : schedule) trial_of[{a.session, a.client_order_id}] = a.trial;

  // Merge by time; on equal times sends come first (a reply can't precede its request).
  std::size_t si = 0, ri = 0;
  Row row;
  while (si < sends.size() || ri < recvs.size()) {
    const bool take_send =
        ri == recvs.size() || (si < sends.size() && sends[si].t_pre <= recvs[ri].t_recv);
    row.clear();
    row.s(info.run_id).s(info.experiment);
    if (take_send) {
      const SendRec& r = sends[si++];
      if (r.trial >= 0) row.i(r.trial).s(info.arm);
      else row.empty().empty();
      row.u(wire_session(info, r.session)).s("send").c(r.msg_type);
      const bool order_msg = r.msg_type == 'O' || r.msg_type == 'X' || r.msg_type == 'M';
      if (order_msg) row.u(r.client_seq).u(r.client_order_id);
      else row.empty().empty();
      if (r.msg_type == 'O' || r.msg_type == 'M') row.i(r.price).u(r.qty);
      else row.empty().empty();
      row.empty().empty().empty().empty().empty().empty().empty();  // exchange-only fields
      if (r.planned_ns) row.i(r.planned_ns);
      else row.empty();
      row.i(r.t_pre).i(r.t_post).empty().empty();
    } else {
      const RecvRec& r = recvs[ri++];
      std::uint64_t cl = 0;
      bool has_cl = false;
      std::visit(
          [&](const auto& m) {
            if constexpr (requires { m.client_order_id; }) {
              cl = m.client_order_id;
              has_cl = true;
            }
          },
          r.msg);
      const auto it = has_cl ? trial_of.find({r.session, cl}) : trial_of.end();
      if (it != trial_of.end()) row.u(it->second).s(info.arm);
      else row.empty().empty();
      row.u(wire_session(info, r.session)).s("recv");
      const std::uint64_t seq = std::visit([](const auto& m) { return m.exchange_seq; }, r.msg);
      const std::uint64_t ts = std::visit([](const auto& m) { return m.exchange_ts; }, r.msg);
      // Field order after dir: msg_type, client_seq, client_order_id, price, qty,
      // exchange_seq, exchange_ts_ns, exchange_order_id, match_id, leaves_qty, reason, ack_type.
      if (const auto* a = std::get_if<obx::Ack>(&r.msg)) {
        row.c('A').u(a->client_seq).u(a->client_order_id).i(a->price).empty().u(seq).u(ts)
            .u(a->exchange_order_id).empty().u(a->leaves_qty).empty().u(a->ack_type);
      } else if (const auto* c = std::get_if<obx::CancelAck>(&r.msg)) {
        row.c('C').u(c->client_seq).u(c->client_order_id).empty().u(c->canceled_qty).u(seq).u(ts)
            .u(c->exchange_order_id).empty().empty().u(c->reason).empty();
      } else if (const auto* j = std::get_if<obx::Reject>(&r.msg)) {
        row.c('J').u(j->client_seq).u(j->client_order_id).empty().empty().u(seq).u(ts)
            .empty().empty().empty().u(j->reason).empty();
      } else if (const auto* fl = std::get_if<obx::Fill>(&r.msg)) {
        row.c('F').empty().u(fl->client_order_id).i(fl->price).u(fl->qty).u(seq).u(ts)
            .u(fl->exchange_order_id).u(fl->match_id).u(fl->leaves_qty).empty().empty();
      } else {
        const auto& g = std::get<obx::LogonResponse>(r.msg);
        row.c('G').empty().empty().empty().empty().u(seq).u(ts).empty().empty().empty().u(g.status).empty();
      }
      row.empty().empty().empty().i(r.t_recv).u(r.read_id);
    }
    std::fprintf(f.get(), "%s\n", row.str().c_str());
  }
  return std::ferror(f.get()) == 0;
}

bool write_md_csv(const std::string& path, const std::vector<MdRec>& md) {
  File f(std::fopen(path.c_str(), "w"));
  if (!f) return false;
  std::fprintf(f.get(), "read_id,local_ns,feed_seq,msg_type,exchange_ts_ns,price,qty,side,match_id\n");
  for (const MdRec& r : md) {
    if (r.heartbeat) {
      std::fprintf(f.get(), "%" PRIu64 ",%" PRId64 ",%" PRIu64 ",H,,,,,\n", r.read_id, r.t_recv, r.feed_seq);
    } else if (const auto* b = std::get_if<obx::MdBookUpdate>(&r.msg)) {
      std::fprintf(f.get(), "%" PRIu64 ",%" PRId64 ",%" PRIu64 ",B,%" PRIu64 ",%" PRId64 ",%" PRIu64 ",%u,\n",
                   r.read_id, r.t_recv, r.feed_seq, b->exchange_ts, b->price, b->level_qty, b->side);
    } else {
      const auto& t = std::get<obx::MdTrade>(r.msg);
      std::fprintf(f.get(), "%" PRIu64 ",%" PRId64 ",%" PRIu64 ",T,%" PRIu64 ",%" PRId64 ",%u,%u,%" PRIu64 "\n",
                   r.read_id, r.t_recv, r.feed_seq, t.exchange_ts, t.price, t.qty, t.aggressor_side, t.match_id);
    }
  }
  return std::ferror(f.get()) == 0;
}

bool write_schedule_csv(const std::string& path, const RunInfo& info, const std::vector<Action>& schedule) {
  File f(std::fopen(path.c_str(), "w"));
  if (!f) return false;
  std::fprintf(f.get(), "trial,arm,session_id,planned_ns,action,client_order_id,price,qty,side,warmup\n");
  for (const Action& a : schedule)
    std::fprintf(f.get(), "%u,%s,%u,%" PRId64 ",%c,%" PRIu64 ",%" PRId64 ",%u,%u,%d\n", a.trial, info.arm.c_str(),
                 wire_session(info, a.session), a.planned_ns, a.action, a.client_order_id, a.price, a.qty, a.side,
                 a.warmup ? 1 : 0);
  return std::ferror(f.get()) == 0;
}

bool write_clock_csv(const std::string& path, const std::vector<ClockRec>& clock) {
  File f(std::fopen(path.c_str(), "w"));
  if (!f) return false;
  std::fprintf(f.get(), "steady_before_ns,utc_ns,steady_after_ns\n");
  for (const ClockRec& c : clock)
    std::fprintf(f.get(), "%" PRId64 ",%" PRIu64 ",%" PRId64 "\n", c.steady_before, c.utc, c.steady_after);
  return std::ferror(f.get()) == 0;
}

}  // namespace probe
