#pragma once
#include <ArduinoJson.h>
#include <stddef.h>
#include <stdlib.h>

// Bounds memory for a single untrusted JSON parse, including allocation
// headers. The allocator must outlive its JsonDocument.
class JsonBudget : public ArduinoJson::Allocator {
    struct alignas(max_align_t) Header { size_t bytes; };
    size_t used_ = 0;
    const size_t limit_;
public:
    explicit JsonBudget(size_t limit = 8192) : limit_(limit) {}
    void* allocate(size_t size) override {
        if (size > limit_ - used_ || sizeof(Header) > limit_ - used_ - size) return nullptr;
        size_t bytes = size + sizeof(Header);
        auto* h = static_cast<Header*>(malloc(bytes));
        if (!h) return nullptr;
        h->bytes = bytes;
        used_ += bytes;
        return h + 1;
    }
    void deallocate(void* pointer) override {
        if (!pointer) return;
        auto* h = static_cast<Header*>(pointer) - 1;
        used_ -= h->bytes;
        free(h);
    }
    void* reallocate(void* pointer, size_t size) override {
        if (!pointer) return allocate(size);
        if (!size) { deallocate(pointer); return nullptr; }
        auto* old = static_cast<Header*>(pointer) - 1;
        const size_t base = used_ - old->bytes;
        if (size > limit_ - base || sizeof(Header) > limit_ - base - size) return nullptr;
        const size_t bytes = size + sizeof(Header);
        auto* h = static_cast<Header*>(realloc(old, bytes));
        if (!h) return nullptr;
        h->bytes = bytes;
        used_ = base + bytes;
        return h + 1;
    }
};
