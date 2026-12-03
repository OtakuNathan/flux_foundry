#include "../memory/hazard_ptr.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <vector>

struct counted_node {
    int* destroyed;
    ~counted_node() { ++*destroyed; }
};

namespace {
bool check_shutdown = false;
int shutdown_parent = 0, shutdown_child = 0, shutdown_protected = 0;

void verify_shutdown() noexcept {
    if (check_shutdown && (shutdown_parent != 1 || shutdown_child != 1 || shutdown_protected != 1)) {
        std::fprintf(stderr, "Shutdown failed to drain nested orphan retirements: %d/%d/%d\n",
                     shutdown_parent, shutdown_child, shutdown_protected);
        std::_Exit(1);
    }
}

void prepare_shutdown_orphans() {
    // Use raw slots so the initial thread's TLS destructor cannot clear both
    // hazards before the manager destructor takes its first snapshot.
    auto& manager = flux_foundry::detail::hp_mgr::instance();
    auto* parent = new counted_node{&shutdown_parent};
    auto* child = new counted_node{&shutdown_child};
    auto* protected_node = new counted_node{&shutdown_protected};
    auto* protected_slot = &manager.slots[flux_foundry::MAX_SLOT - 1].ptr;
    auto& parent_slot = manager.slots[flux_foundry::MAX_SLOT - 2].ptr;
    protected_slot->store(protected_node, std::memory_order_seq_cst);
    parent_slot.store(parent, std::memory_order_seq_cst);
    std::thread worker([=] {
        flux_foundry::hazard_ptr::retire(protected_node);
        flux_foundry::hazard_ptr::retire(parent, [=](counted_node* p) noexcept {
            flux_foundry::hazard_ptr::retire(child, [=](counted_node* q) noexcept {
                protected_slot->store(nullptr, std::memory_order_seq_cst);
                delete q;
            });
            delete p;
        });
    });
    worker.join();
    parent_slot.store(nullptr, std::memory_order_seq_cst);
    check_shutdown = true;
}
} // namespace

int main() {
    // Register before the manager is initialized; check after its destructor.
    if (std::atexit(verify_shutdown) != 0) return 1;
    constexpr std::size_t owner_capacity =
        flux_foundry::MAX_SLOT / flux_foundry::HP_PER_THREAD;

    std::atomic<std::size_t> ready{0};
    std::atomic<std::size_t> unexpected{0};
    std::atomic<bool> release{false};
    std::vector<std::thread> threads;
    threads.reserve(owner_capacity);

    for (std::size_t i = 0; i < owner_capacity; ++i) {
        threads.emplace_back([&] {
            std::array<flux_foundry::hazard_ptr,
                       flux_foundry::HP_PER_THREAD> holders;
            for (auto& hp : holders) {
                if (!hp.acquire_slot()) {
                    unexpected.fetch_add(1, std::memory_order_relaxed);
                }
            }
            ready.fetch_add(1, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
        });
    }

    while (ready.load(std::memory_order_acquire) != owner_capacity) {
        std::this_thread::yield();
    }

    {
        flux_foundry::hazard_ptr retrying;
        if (retrying.acquire_slot() != nullptr) {
            unexpected.fetch_add(1, std::memory_order_relaxed);
        }

#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
        std::atomic<int*> target{nullptr};
        try {
            retrying.protect(target);
            unexpected.fetch_add(1, std::memory_order_relaxed);
        } catch (const std::runtime_error&) {
        } catch (...) {
            unexpected.fetch_add(1, std::memory_order_relaxed);
        }
#endif

        std::atomic<bool> challenger_observed_full{false};
        std::atomic<bool> challenger_acquired{false};
        std::thread challenger([&] {
            flux_foundry::hazard_ptr hp;
            if (hp.acquire_slot() != nullptr) {
                unexpected.fetch_add(1, std::memory_order_relaxed);
                challenger_observed_full.store(true, std::memory_order_release);
                challenger_acquired.store(true, std::memory_order_release);
                return;
            }

            challenger_observed_full.store(true, std::memory_order_release);
            while (!hp.acquire_slot()) {
                std::this_thread::yield();
            }
            challenger_acquired.store(true, std::memory_order_release);
        });

        while (!challenger_observed_full.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        release.store(true, std::memory_order_release);

        for (auto& thread : threads) {
            thread.join();
        }
        challenger.join();

        if (!challenger_acquired.load(std::memory_order_acquire)) {
            unexpected.fetch_add(1, std::memory_order_relaxed);
        }

        if (retrying.acquire_slot() == nullptr) {
            unexpected.fetch_add(1, std::memory_order_relaxed);
        }
    }

    int parent_destroyed = 0;
    int child_destroyed = 0;
    int dummy_destroyed = 0;
    auto* parent = new counted_node{&parent_destroyed};
    auto* child = new counted_node{&child_destroyed};
    std::atomic<counted_node*> parent_source{parent};
    std::atomic<counted_node*> child_source{child};
    flux_foundry::hazard_ptr parent_hp;
    flux_foundry::hazard_ptr child_hp;

    if (!parent_hp.acquire_slot() || !child_hp.acquire_slot()) {
        return 1;
    }
    parent_hp.protect(parent_source);
    child_hp.protect(child_source);
    parent_source.store(nullptr, std::memory_order_release);
    child_source.store(nullptr, std::memory_order_release);

    flux_foundry::hazard_ptr::retire(parent, [child](counted_node* p) noexcept {
        flux_foundry::hazard_ptr::retire(child);
        delete p;
    });
    parent_hp.unprotect();

    for (int i = 0; i < 31; ++i) {
        flux_foundry::hazard_ptr::retire(new counted_node{&dummy_destroyed});
    }
    child_hp.unprotect();
    for (int i = 0; i < 32; ++i) {
        flux_foundry::hazard_ptr::retire(new counted_node{&dummy_destroyed});
    }

    // First sweep may leave a child appended by the parent's deleter.
    while (flux_foundry::hazard_ptr::sweep_and_reclaim()) {}

    int exiting_parent_destroyed = 0, exiting_child_destroyed = 0;
    std::thread exiting([&] {
        auto* child = new counted_node{&exiting_child_destroyed};
        flux_foundry::hazard_ptr::retire(new counted_node{&exiting_parent_destroyed},
            [child](counted_node* p) noexcept {
                flux_foundry::hazard_ptr::retire(child);
                delete p;
            });
    });
    exiting.join();
    if (exiting_parent_destroyed != 1) return 1;
    while (flux_foundry::hazard_ptr::sweep_and_reclaim()) {}
    if (exiting_child_destroyed != 1) return 1;

    int null_deleter_calls = 0;
    flux_foundry::hazard_ptr::retire(
        static_cast<counted_node*>(nullptr),
        [&null_deleter_calls](counted_node*) noexcept { ++null_deleter_calls; });

    if (parent_destroyed != 1 || child_destroyed != 1 ||
        dummy_destroyed != 63 || null_deleter_calls != 0) {
        unexpected.fetch_add(1, std::memory_order_relaxed);
    }

    if (unexpected.load(std::memory_order_relaxed) != 0) return 1;
    prepare_shutdown_orphans();
    return 0;
}
