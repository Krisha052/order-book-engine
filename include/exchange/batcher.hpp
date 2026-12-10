#pragma once

// Micro-batching (DESIGN.md section 7, behavior (a)).
//
// Time on the exchange's steady clock is cut into windows
// [origin + kN, origin + (k+1)N). A message belongs to the window containing
// the time the engine thread took it off the inbound ring (its dequeue time).
// When a window's end boundary has passed, the whole pending batch is handed
// to the caller, in dequeue order.
//
// The class reads no clock: the caller passes every time in, so tests drive it
// with a fake clock. Usage on the engine thread:
//
//   pop m; t = now;  if (b.due(t)) process(b.take());  b.add(m, t);
//   idle:            if (b.due(now)) process(b.take());
//
// Processing the due batch before adding keeps a message dequeued at or after
// the boundary out of the batch that boundary closes.

#include <cstdint>
#include <utility>
#include <vector>

namespace obx {

template <class T>
class Batcher {
 public:
  struct Item {
    T msg;
    std::int64_t t_dequeue;
  };

  Batcher(std::int64_t origin_ns, std::int64_t interval_ns, std::size_t reserve = 4096)
      : origin_(origin_ns), n_(interval_ns) {
    pending_.reserve(reserve);
    out_.reserve(reserve);
  }

  // Index of the window containing t (floor division, also before origin).
  std::int64_t window_of(std::int64_t t) const {
    const std::int64_t d = t - origin_;
    return d >= 0 ? d / n_ : -((-d + n_ - 1) / n_);
  }
  // End boundary of window k: the time its batch becomes due.
  std::int64_t window_end(std::int64_t k) const { return origin_ + (k + 1) * n_; }

  bool empty() const { return pending_.empty(); }
  std::size_t size() const { return pending_.size(); }
  // Window and boundary of the pending batch (meaningful only when !empty()).
  std::int64_t window() const { return window_; }
  std::int64_t boundary() const { return window_end(window_); }

  // True when there is a pending batch and its boundary has been reached.
  bool due(std::int64_t now) const { return !pending_.empty() && now >= boundary(); }

  // Adds a message dequeued at t. Returns false (and adds nothing) if a
  // pending batch is already due at t: the caller must take() it first.
  bool add(const T& m, std::int64_t t) {
    if (pending_.empty()) window_ = window_of(t);
    else if (t >= boundary()) return false;
    pending_.push_back({m, t});
    return true;
  }

  // Hands over the pending batch (in dequeue order) and empties it. The
  // returned vector stays valid until the next take(); no allocation once
  // both buffers have grown to the largest batch.
  std::vector<Item>& take() {
    out_.clear();
    std::swap(out_, pending_);
    return out_;
  }

 private:
  std::int64_t origin_, n_;
  std::int64_t window_ = 0;
  std::vector<Item> pending_, out_;
};

}  // namespace obx
