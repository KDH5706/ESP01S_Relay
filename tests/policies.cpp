#include "RequestPolicy.h"
#include "ConfigPolicy.h"
#include "JsonBudget.h"
#include <assert.h>
#include <iostream>
#include <map>
#include <string>

struct FakeFS {
    std::map<std::string, std::string> files;
    bool failRemove = false, failRename = false;
    bool exists(const char* p) { return files.count(p); }
    bool remove(const char* p) {
        if (failRemove) return false;
        return files.erase(p) == 1;
    }
    bool rename(const char* src, const char* dst) {
        if (failRename || !exists(src)) return false;
        files[dst] = files[src];
        files.erase(src);
        return true;
    }
};

int main() {
    RelayAdmission relay;
    const auto earlier = relay.epoch();
    assert(relay.allowsOn(earlier));
    assert(relay.acceptOff());
    assert(!relay.acceptOff());
    assert(!relay.allowsOn(earlier));
    assert(!relay.allowsOn(relay.epoch()));
    relay.completeOff();
    assert(!relay.allowsOn(earlier)); // Old queued or partial ON remains invalid.
    assert(relay.allowsOn(relay.epoch())); // Explicit new ON can work.
    for (unsigned i = 0; i < 10000; ++i) {
        auto epoch = relay.epoch();
        assert(relay.acceptOff());
        relay.completeOff();
        assert(!relay.allowsOn(epoch));
    }

    // Same FIFO implementation as the firmware, independent of the OFF lane.
    struct TestJob { int id = 0; uint32_t epoch = 0; };
    RequestFifo<TestJob, 3> queue;
    for (int i = 1; i <= 3; ++i) {
        TestJob job; job.id = i; job.epoch = relay.epoch();
        assert(queue.push(std::move(job)));
    }
    assert(queue.full() && !queue.push(TestJob{}));
    assert(relay.acceptOff()); // Accepted despite full ordinary FIFO.
    relay.completeOff();
    TestJob job;
    assert(queue.pop(job) && job.id == 1 && !relay.allowsOn(job.epoch));
    TestJob newer; newer.id = 4; newer.epoch = relay.epoch();
    assert(queue.push(std::move(newer)));
    assert(queue.pop(job) && job.id == 2 && !relay.allowsOn(job.epoch));
    assert(queue.pop(job) && job.id == 3 && !relay.allowsOn(job.epoch));
    assert(queue.pop(job) && job.id == 4 && relay.allowsOn(job.epoch));
    assert(!queue.pop(job));

    BodyPool pool;
    int a, b, c, d;
    auto* big = pool.start(&a, 4096, false, 10, 0);
    assert(big && pool.bytes() == 4097);
    assert(!pool.start(&b, 1, false, 10, 0));
    auto* small1 = pool.start(&b, 256, true, 10, 1);
    auto* small2 = pool.start(&c, 256, true, 10, 1);
    assert(small1 && small2 && pool.bytes() == 4611);
    assert(!pool.start(&d, 1, true, 10, 1));
    const uint8_t bytes[] = {'a','b','c'};
    assert(!pool.append(*small1, bytes, 1, 1, 256));
    assert(pool.append(*small1, bytes, 3, 0, 256));
    assert(!pool.append(*small1, bytes, 1, 0, 256));
    assert(!pool.append(*small1, bytes, 1, 3, 255));
    assert(!small1->complete());
    auto token = small1->token;
    pool.release(&b, token);
    auto* reused = pool.start(&b, 3, true, 11, 2);
    assert(reused && reused->token != token);
    assert(pool.append(*reused, bytes, 1, 0, 3));
    assert(pool.append(*reused, bytes + 1, 2, 1, 3));
    assert(reused->complete() && !strcmp(reused->data, "abc"));
    pool.release(&b, token); // stale disconnect
    assert(pool.find(&b) == reused);
    pool.expire(8011);
    assert(pool.bytes() == 0);
    auto* wrap = pool.start(&a, 1, true, UINT32_MAX - 10, 0);
    assert(wrap);
    pool.expire(7988);
    assert(pool.find(&a));
    pool.expire(7989);
    assert(!pool.find(&a));
    assert(!pool.start(&a, 4097, false, 0, 0));
    assert(!pool.start(&a, 0, false, 0, 0));
    for (unsigned i = 0; i < 10000; ++i) {
        auto* s = pool.start(&a, 15, true, i, i);
        assert(s); pool.release(&a, s->token);
        assert(pool.bytes() == 0);
    }

    for (int state = 0; state < 2; ++state)
        for (int oldInch = 0; oldInch < 2; ++oldInch)
            for (int newInch = 0; newInch < 2; ++newInch)
                assert(restoreStateForConfig(state, oldInch, newInch) ==
                       (state && !oldInch && !newInch));

    FakeFS normal;
    normal.files = {{"/config.json","old"}, {"/config.bak","older"}, {"/config.tmp","new"}};
    auto fail = normal;
    fail.failRemove = true;
    assert(!commitReset(fail, [] { return true; }));
    assert(fail.files == normal.files);
    fail = normal; fail.failRename = true;
    assert(!commitReset(fail, [] { return true; }));
    assert(fail.files["/config.json"] == "old");
    assert(!fail.exists("/config.bak"));
    fail = normal;
    assert(!commitReset(fail, [] { return false; }));
    assert(fail.files == normal.files);
    assert(commitReset(normal, [] { return true; }));
    assert(normal.files["/config.json"] == "new");
    assert(!normal.exists("/config.bak") && !normal.exists("/config.tmp"));
    FakeFS first;
    first.files["/config.tmp"] = "new";
    assert(commitReset(first, [] { return false; }));

    JsonBudget budget(256);
    auto* ptr = budget.allocate(64);
    assert(ptr);
    memset(ptr, 0x5a, 64);
    assert(!budget.allocate(256));
    assert(!budget.reallocate(ptr, 256));
    assert(static_cast<unsigned char*>(ptr)[63] == 0x5a);
    ptr = budget.reallocate(ptr, 100);
    assert(ptr && static_cast<unsigned char*>(ptr)[63] == 0x5a);
    ptr = budget.reallocate(ptr, 8);
    assert(ptr);
    budget.deallocate(ptr);
    ptr = budget.allocate(128);
    assert(ptr);
    assert(!budget.reallocate(ptr, 0));
    ptr = budget.allocate(128);
    assert(ptr);
    budget.deallocate(ptr);

    std::cout << "PASS: OFF epoch, bounded body pool, chunks/disconnect/expiry/wrap, RESTORE projection, reset failures, JSON allocation budget\n";
}
