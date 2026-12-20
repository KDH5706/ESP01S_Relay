#pragma once
#include <stddef.h>
// Host test interface stand-in, NOT ArduinoJson implementation.
namespace ArduinoJson {
class Allocator {
public:
    virtual void* allocate(size_t) = 0;
    virtual void deallocate(void*) = 0;
    virtual void* reallocate(void*, size_t) = 0;
};
}
