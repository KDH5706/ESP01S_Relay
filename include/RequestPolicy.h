#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

// ESP8266 cooperative context only; never call from an ISR.
class RelayAdmission {
    uint32_t epoch_ = 0;
    bool pending_ = false;
public:
    uint32_t epoch() const { return epoch_; }
    bool pending() const { return pending_; }
    bool allowsOn(uint32_t epoch) const { return !pending_ && epoch == epoch_; }
    bool acceptOff() {
        if (pending_) return false;
        ++epoch_;
        pending_ = true;
        return true;
    }
    void completeOff() { pending_ = false; }
};

// A single large body and two small relay bodies. Large relay requests still
// support the original 4096-byte limit, using the shared large lane.
class BodyPool {
public:
    static constexpr size_t MAX_BODY = 4096;
    static constexpr size_t SMALL_BODY = 256;
    static constexpr uint32_t TTL = 8000;
    struct Slot {
        const void* owner = nullptr;
        char* data = nullptr;
        size_t total = 0, received = 0;
        uint32_t token = 0, started = 0, epoch = 0;
        bool complete() const { return data && received == total; }
    };
private:
    Slot slots_[3];
    uint32_t serial_ = 0;
public:
    BodyPool() = default;
    BodyPool(const BodyPool&) = delete;
    BodyPool& operator=(const BodyPool&) = delete;
    ~BodyPool() { for (auto& s : slots_) free(s.data); }
    Slot* find(const void* owner) {
        for (auto& s : slots_) if (s.data && s.owner == owner) return &s;
        return nullptr;
    }
    Slot* start(const void* owner, size_t total, bool relay, uint32_t now, uint32_t epoch) {
        if (!owner || !total || total > MAX_BODY || find(owner)) return nullptr;
        const size_t first = relay && total <= SMALL_BODY ? 1 : 0;
        const size_t end = first ? 3 : 1;
        for (size_t i = first; i < end; ++i) {
            auto& s = slots_[i];
            if (s.data) continue;
            char* data = static_cast<char*>(malloc(total + 1));
            if (!data) return nullptr;
            s.owner = owner; s.data = data; s.total = total; s.received = 0;
            s.token = ++serial_; s.started = now; s.epoch = epoch;
            s.data[total] = '\0';
            return &s;
        }
        return nullptr;
    }
    void release(const void* owner, uint32_t token) {
        auto* s = find(owner);
        if (!s || s->token != token) return;
        free(s->data);
        *s = Slot{};
    }
    bool append(Slot& s, const uint8_t* data, size_t len, size_t index, size_t total) {
        if (!s.data || total != s.total || index != s.received ||
            index > total || len > total - index) return false;
        memcpy(s.data + index, data, len);
        s.received += len;
        return true;
    }
    void expire(uint32_t now) {
        for (auto& s : slots_) if (s.data && now - s.started >= TTL)
            release(s.owner, s.token);
    }
    size_t bytes() const {
        size_t n = 0;
        for (const auto& s : slots_) if (s.data) n += s.total + 1;
        return n;
    }
};

template<class Job, size_t Capacity>
class RequestFifo {
    Job jobs_[Capacity];
    size_t head_ = 0, count_ = 0;
public:
    size_t size() const { return count_; }
    bool full() const { return count_ == Capacity; }
    bool push(Job&& job) {
        if (full()) return false;
        jobs_[(head_ + count_) % Capacity] = std::move(job);
        ++count_;
        return true;
    }
    bool pop(Job& job) {
        if (!count_) return false;
        job = std::move(jobs_[head_]);
        jobs_[head_] = Job{};
        head_ = (head_ + 1) % Capacity;
        --count_;
        return true;
    }
};
