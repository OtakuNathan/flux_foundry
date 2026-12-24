#include "lifecycle_test_support.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

using namespace flux_foundry;

namespace {
    using E = lifecycle_test::error;
    using result = result_t<int, E>;
#define CHECK(e)                                                                                   \
    do {                                                                                           \
        if (!(e)) {                                                                                \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                   \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)

    struct monitor {
        std::vector<task_wrapper_sbo> pending;
        std::atomic<int> alive{0}, cancelled{0}, delivered{0};
        size_t started = 0;
        int winner = -1;
        bool failed = false;
        std::vector<int> values;

        explicit monitor(size_t n) : pending(n) {}

        void complete(size_t i) {
            CHECK(pending[i]);
            auto callback = std::move(pending[i]);
            callback();
        }
    };

    struct request {
        monitor* owner;
        size_t i;
        bool succeed;
        bool immediate;
    };

    struct leaf final : awaitable_base<leaf, int, E> {
        using async_result_type = result;
        request job;

        explicit leaf(result_t<request, E>&& r) noexcept : job(r.value()) {
            ++job.owner->alive;
        }

        ~leaf() noexcept {
            --job.owner->alive;
        }

        bool available() const noexcept {
            return true;
        }

        void cancel() noexcept {
            ++job.owner->cancelled;
        }

        int submit() noexcept {
            ++job.owner->started;
            retain();
            auto callback = [this]() noexcept {
                if (job.succeed) {
                    resume(result(value_tag, int(job.i)));
                } else {
                    resume(result(error_tag, lifecycle_test::failure()));
                }
                release();
            };
            if (job.immediate) {
                callback();
            } else {
                job.owner->pending[job.i] = task_wrapper_sbo(callback);
            }
            return 0;
        }
    };

    using BP = decltype(make_blueprint<request, E>() | await<leaf>() | end());
    using batch = dynamic_batch<BP>;

    using fast_all = dynamic_when_all_fast<BP>;
    using fast_any = dynamic_when_any_fast<BP>;
    using fast_settled = dynamic_when_all_settled_fast<BP>;
    static_assert(is_fast_awaitable_v<fast_all> && is_fast_awaitable_v<fast_any> &&
                      is_fast_awaitable_v<fast_settled>,
                  "Fast groups must skip controller registration");

    template <class Group>
    struct sink {
        using value_type = typename Group::async_result_type;
        monitor* m;

        void emplace(value_type&& r) noexcept {
            CHECK(++m->delivered == 1);
            m->failed = r.has_error();
            if (!m->failed) {
                using winner_only = disjunction<std::is_same<Group, dynamic_when_any<BP>>,
                                                std::is_same<Group, fast_any>>;
                read(r.value(), winner_only{});
            }
        }

        template <class T>
        void read(T& items, std::false_type) noexcept {
            for (size_t i = 0; i < items.size(); ++i) {
                m->values.push_back(items[i].has_value() ? items[i].value() : -1);
            }
        }

        template <class T>
        void read(T& item, std::true_type) noexcept {
            m->winner = int(item.winner());
            CHECK(item.get().value() == m->winner);
        }
    };

    template <class Parent, class Group>
    auto run(Parent& parent, batch job, sink<Group> out, std::false_type) {
        auto runner = make_runner_view(parent, out);
        CHECK(runner(std::move(job)));
        return runner.get_controller();
    }

    template <class Parent, class Group>
    lite_ptr<flow_controller> run(Parent& parent, batch job, sink<Group> out, std::true_type) {
        auto runner = make_fast_runner_view(parent, out);
        CHECK(runner(std::move(job)));
        return {};
    }

    template <class Group>
    auto start(monitor& m, size_t width, size_t failures = 0, bool immediate = false) {
        static auto parent = make_blueprint<batch, E>() | await<Group>() | end();
        auto bp = make_blueprint<request, E>() | await<leaf>() | end();
        batch job{make_lite_ptr<BP>(std::move(bp)), {}, width};
        for (size_t i = 0; i < m.pending.size(); ++i) {
            job.inputs.push_back({&m, i, i >= failures, immediate});
        }
        return run(parent, std::move(job), sink<Group>{&m}, is_fast_awaitable<Group>{});
    }

    using all = dynamic_when_all<BP>;
    using any = dynamic_when_any<BP>;
    using settled = dynamic_when_all_settled<BP>;

    template <class Group>
    void invalid_batches() {
        struct rejection {
            using value_type = typename Group::async_result_type;
            int* delivered;

            void emplace(value_type&& r) noexcept {
                CHECK(r.has_error());
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
                try {
                    std::rethrow_exception(r.error());
                } catch (const flow_error& e) {
                    CHECK(e.code() == flow_error_code::async_submission_failed);
                    CHECK(e.submit_code() == -1);
                }
#else
                CHECK(r.error() == lifecycle_test::failure());
#endif
                ++*delivered;
            }
        };

        auto parent = make_blueprint<batch, E>() | await<Group>() | end();
        auto bp = make_lite_ptr<BP>(make_blueprint<request, E>() | await<leaf>() | end());
        for (size_t width : {0u, 1u}) {
            monitor m(3);
            batch job{width ? lite_ptr<BP>{} : bp, {}, width};
            job.inputs.resize(m.pending.size(), request{&m, 0, true, true});
            int delivered = 0;
            auto runner = make_runner_view(parent, rejection{&delivered});
            CHECK(runner(std::move(job)));
            CHECK(delivered == 1 && !m.started);
        }
    }

    template <template <class> class Settled>
    void retained_results() {
        using owned = std::unique_ptr<int>;
        auto leaf_bp = make_blueprint<owned, E>() | transform([](owned p) noexcept {
                           return p;
                       }) |
                       end();
        using child = decltype(leaf_bp);
        using group = Settled<child>;
        using reply = typename group::async_result_type;

        struct store {
            using value_type = reply;
            inplace_t<reply>* destination;

            void emplace(value_type&& r) noexcept {
                destination->emplace(std::move(r));
            }
        };

        inplace_t<reply> first, second;
        {
            auto bp = make_lite_ptr<child>(std::move(leaf_bp));
            auto parent = make_blueprint<dynamic_batch<child>, E>() | await<group>() | end();
            int count = 1;
            for (auto destination : {&first, &second}) {
                dynamic_batch<child> jobs{bp, {}, 1};
                for (int i = 0; i < count; ++i) {
                    jobs.inputs.emplace_back(new int(42 + i));
                }
                auto runner = make_runner_view(parent, store{destination});
                CHECK(runner(std::move(jobs)));
                ++count;
            }
        }
        CHECK(first.get().value().size() == 1);
        CHECK(second.get().value().size() == 2);
        auto moved = std::move(second.get().value()[1].value());
        CHECK(*moved == 43 && *first.get().value()[0].value() == 42);
    }

    void fixed() {
        {
            monitor m(0);
            start<all>(m, 1);
            CHECK(m.delivered == 1 && !m.failed);
        }
        {
            monitor m(0);
            start<any>(m, 1);
            CHECK(m.delivered == 1 && m.failed);
        }
        {
            monitor m(10000);
            start<all>(m, 4, 0, true);
            CHECK(m.values.size() == 10000 && m.values.back() == 9999 && m.alive == 0);
        }
        {
            monitor m(5);
            start<settled>(m, 2, 2);
            CHECK(m.started == 2);
            for (size_t i = 1; i < 5; ++i) {
                m.complete(i);
                CHECK(m.started == (i < 4 ? i + 2 : 5));
            }
            CHECK(!m.delivered);
            m.complete(0);
            CHECK(m.values == std::vector<int>({-1, -1, 2, 3, 4}) && m.alive == 0);
        }
        {
            monitor m(6);
            start<any>(m, 3, 1);
            m.complete(0);
            CHECK(!m.delivered && m.started == 4);
            m.complete(3);
            CHECK(m.winner == 3 && m.cancelled == 2 && m.started == 4);
            m.complete(2);
            m.complete(1);
            CHECK(m.alive == 0 && m.delivered == 1);
        }
        {
            monitor m(8);
            start<any>(m, 3, 8, true);
            CHECK(m.failed && m.started == 8);
        }
        {
            monitor m(8);
            start<all>(m, 3, 1);
            m.complete(0);
            CHECK(m.failed && m.cancelled == 2 && m.started == 3);
            m.complete(1);
            m.complete(2);
            CHECK(m.alive == 0 && m.delivered == 1);
        }
        {
            monitor m(8);
            auto ctrl = start<settled>(m, 2);
            ctrl->cancel(true);
            CHECK(m.failed && m.cancelled == 2 && m.started == 2);
            m.complete(0);
            m.complete(1);
            CHECK(m.alive == 0 && m.delivered == 1);
        }
    }

    void fast_groups() {
        {
            monitor m(8);
            start<fast_all>(m, 3, 1);
            m.complete(0);
            CHECK(!m.delivered && m.started == 3 && m.cancelled == 0);
            m.complete(1);
            CHECK(!m.delivered && m.started == 3);
            m.complete(2);
            CHECK(m.delivered == 1 && m.failed && m.started == 3 && m.alive == 0);
        }
        {
            monitor m(6);
            start<fast_any>(m, 3, 1);
            m.complete(0);
            m.complete(3);
            CHECK(m.winner == 3 && m.cancelled == 0 && m.started == 4);
            m.complete(1);
            m.complete(2);
            CHECK(m.alive == 0 && m.delivered == 1 && m.started == 4);
        }
        {
            monitor m(10000);
            start<fast_settled>(m, 1, 1, true);
            CHECK(m.values.size() == 10000 && m.values.front() == -1 && m.values.back() == 9999);
        }
        {
            monitor m(5);
            start<fast_any>(m, 2, 5, true);
            CHECK(m.failed && m.started == 5 && m.delivered == 1);
        }
    }

    template <class Group>
    void race(bool cancel_parent, size_t failures) {
        monitor m(4);
        auto controller = start<Group>(m, 4, failures);
        CHECK(m.started == 4);
        std::atomic<bool> go{false};
        std::thread workers[4];
        for (size_t i = 0; i < 4; ++i) {
            workers[i] = std::thread([&, i] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                m.complete(i);
            });
        }
        go.store(true, std::memory_order_release);
        if (cancel_parent) {
            controller->cancel(true);
        }
        for (auto& t : workers) {
            t.join();
        }
        CHECK(m.delivered == 1 && m.alive == 0);
        if (!cancel_parent) {
            if (std::is_same<Group, any>::value || std::is_same<Group, fast_any>::value) {
                CHECK(!m.failed && m.winner >= int(failures));
            }
            if (std::is_same<Group, all>::value || std::is_same<Group, fast_all>::value) {
                CHECK(m.failed == (failures > 0));
            }
            if (std::is_same<Group, settled>::value || std::is_same<Group, fast_settled>::value) {
                CHECK(!m.failed && m.values.size() == 4);
            }
        }
    }

    template <class Group>
    void sliding() {
        monitor m(128);
        start<Group>(m, 4, 17);
        for (size_t i = 0; i < m.pending.size(); i += 4) {
            CHECK(m.started == i + 4);
            std::thread first([&] {
                m.complete(i);
            });
            std::thread second([&] {
                m.complete(i + 1);
            });
            m.complete(i + 2);
            m.complete(i + 3);
            first.join();
            second.join();
        }
        CHECK(m.delivered == 1 && m.alive == 0 && m.values.size() == 128);
        for (int i = 0; i < 128; ++i) {
            CHECK(m.values[i] == (i < 17 ? -1 : i));
        }
    }
} // namespace

int main() {
    retained_results<dynamic_when_all_settled>();
    retained_results<dynamic_when_all_settled_fast>();
    invalid_batches<all>();
    invalid_batches<fast_all>();
    fixed();
    fast_groups();
    sliding<settled>();
    sliding<fast_settled>();
    for (unsigned i = 0; i < 24; ++i) {
        race<fast_all>(false, i % 2);
        race<fast_any>(false, i % 4);
        race<fast_settled>(false, i % 4);
        race<all>(i % 3 == 0, i % 2);
        race<any>(i % 3 == 0, i % 4);
        race<settled>(i % 3 == 0, i % 4);
    }
    std::puts("dynamic groups OK");
}
