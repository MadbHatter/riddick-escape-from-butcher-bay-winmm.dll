#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rf {

// DIDEVICEOBJECTDATA as used by DirectInput 3..7 (16 bytes); the engine reads it this way.
struct DIObjectData {
    uint32_t ofs;
    uint32_t data;
    uint32_t timeStamp;
    uint32_t sequence;
};

// Queues buffered mouse events and merges relative motion. Successive samples of the same axis
// (X=0, Y=4, wheel=8) are summed until a button event intervenes, so button/motion order is kept
// while a 1000-8000 Hz mouse produces a handful of events per frame instead of hundreds.
class MouseCoalescer {
public:
    static bool IsAxis(uint32_t ofs) { return ofs == 0 || ofs == 4 || ofs == 8; }

    void Push(const DIObjectData& e) {
        if (IsAxis(e.ofs)) {
            for (size_t i = queue_.size(); i-- > head_;) {
                DIObjectData& q = queue_[i];
                if (!IsAxis(q.ofs)) break;
                if (q.ofs == e.ofs) {
                    q.data = static_cast<uint32_t>(static_cast<int32_t>(q.data) + static_cast<int32_t>(e.data));
                    q.timeStamp = e.timeStamp;
                    q.sequence = e.sequence;
                    return;
                }
            }
        }
        queue_.push_back(e);
    }

    size_t Pop(DIObjectData* out, size_t max) {
        size_t n = 0;
        while (n < max && head_ < queue_.size()) out[n++] = queue_[head_++];
        if (head_ == queue_.size()) Clear();
        return n;
    }

    size_t Size() const { return queue_.size() - head_; }
    void Clear() {
        queue_.clear();
        head_ = 0;
    }

private:
    std::vector<DIObjectData> queue_;
    size_t head_ = 0;
};

}  // namespace rf
