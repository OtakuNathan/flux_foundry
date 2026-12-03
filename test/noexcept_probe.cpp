#include <system_error>
#include <utility>
#include <cstdio>

#include "base/traits.h"
#include "flow/flow_def.h"

namespace flux_foundry {
template <>
struct cancel_error<std::error_code> {
    static std::error_code make(cancel_kind kind) noexcept {
        return std::error_code(kind == cancel_kind::hard ? 1001 : 1002, std::generic_category());
    }
};

template <>
struct awaitable_creating_error<std::error_code> {
    static std::error_code make() noexcept {
        return std::error_code(1003, std::generic_category());
    }
};

template <>
struct async_submission_failed_error<std::error_code> {
    static std::error_code make() noexcept {
        return std::error_code(1004, std::generic_category());
    }
};

template <>
struct async_all_failed_error<std::error_code> {
    static std::error_code make() noexcept {
        return std::error_code(1005, std::generic_category());
    }
};

template <>
struct async_any_failed_error<std::error_code> {
    static std::error_code make(size_t i) noexcept {
        return std::error_code(static_cast<int>(1100 + i), std::generic_category());
    }
};
}

#include "flow/flow.h"
#include "flow/flow_aggregator.h"
#include "memory/inplace_t.h"
#include "task/future_task.h"
#include "utility/concurrent_queues.h"
#include <memory>

using namespace flux_foundry;

struct ex {
    void dispatch(task_wrapper_sbo t) noexcept { t(); }
};

struct aw_noexcept final : awaitable_base<aw_noexcept, int, std::error_code> {
    using async_result_type = result_t<int, std::error_code>;
    int v;

    explicit aw_noexcept(async_result_type&& in) noexcept
        : v(in.has_value() ? in.value() : 0) {}

    int submit() noexcept {
        this->resume(async_result_type(value_tag, v + 1));
        return 0;
    }

    void cancel() noexcept {}

    bool available() const noexcept { return true; }
};

struct recv {
    using value_type = result_t<int, std::error_code>;
    int* out;
    int* ec;

    void emplace(value_type&& r) noexcept {
        if (r.has_value()) {
            *out = r.value();
        } else {
            *ec = r.error().value();
        }
    }
};

static int run_original_probe() {
    ex e;
    int out = 0;
    int ec = 0;

    auto bp = make_blueprint<int, std::error_code>()
        | await<aw_noexcept>(&e)
        | await<aw_noexcept>(&e)
        | end();

    auto p = make_lite_ptr<decltype(bp)>(std::move(bp));
    auto r = make_runner(p, recv{&out, &ec});
    r(10);

    std::printf("out=%d ec=%d\n", out, ec);
    return (out == 12 && ec == 0) ? 0 : 1;
}

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return false; \
} } while (false)

namespace {
struct owner {
    std::unique_ptr<int> n;
    explicit owner(int value) noexcept : n(new (std::nothrow) int(value)) { if (!n) std::abort(); }
    owner(const owner& other) noexcept : owner(*other.n) {}
    owner(owner&&) noexcept = default;
    owner& operator=(const owner&) = delete;
    owner& operator=(owner&&) = delete;
};

struct counted {
    int* deaths;
    explicit counted(int& count) noexcept : deaths(&count) {}
    counted(const counted&) noexcept = default;
    counted(counted&&) noexcept = default;
    counted& operator=(const counted&) noexcept = default;
    counted& operator=(counted&&) noexcept = default;
    ~counted() { ++*deaths; }
};

struct source_target {
    int value;
    int* seen;
    explicit source_target(int* output, source_target** alias) noexcept : value(47), seen(output) { *alias = this; }
    ~source_target() { *seen = -1; }
    void operator()() noexcept { *seen = value; }
};

struct replacement_target {
    int value;
    int* seen;
    explicit replacement_target(const source_target& old, int* output) noexcept
        : value(*output == 0 ? old.value : -1), seen(output) {}
    void operator()() noexcept { *seen = value; }
};

bool storage() {
    const inplace_t<owner> source(17);
    inplace_t<owner> dest(23);
    dest = source;
    CHECK(*dest.get().n == 17 && dest.get().n != source.get().n);
    inplace_t<owner> moved;
    moved = std::move(dest);
    CHECK(*moved.get().n == 17 && !dest.get().n);

    int deaths = 0;
    {
        inplace_t<counted> alive(deaths), empty;
        static_assert(std::is_trivially_copy_assignable<counted>::value, "payload has trivial assignment");
        static_assert(std::is_trivially_move_assignable<counted>::value, "payload has trivial assignment");
        alive = empty;
        CHECK(deaths == 1 && !alive);
        alive.emplace(deaths);
        alive = std::move(empty);
        CHECK(deaths == 2 && !alive);
    }
    CHECK(deaths == 2);

    result_t<int, long> r(value_tag, 1);
    const int value = 92;
    const flux_foundry::error_t<long> failure(83L);
    r = failure;
    CHECK(r.has_error() && r.error() == 83);
    r = value;
    CHECK(r.has_value() && r.value() == 92);
    const result_t<void, short> v(error_tag, short{11});
    result_t<void, long> w(v);
    CHECK(w.has_error() && w.error() == 11);
    w = result_t<void, short>(value_tag);
    CHECK(w.has_value());

    int seen = 0;
    task_wrapper_sbo wrapper;
    source_target* alias = nullptr;
    wrapper.emplace<source_target>(&seen, &alias);
    wrapper.emplace<replacement_target>(*alias, &seen);
    wrapper();
    CHECK(seen == 47);
    return true;
}

result_t<int, std::exception_ptr> twice(int n) noexcept { return result_t<int, std::exception_ptr>(value_tag, n * 2); }

bool tasks() {
    auto first = make_task(&twice, 12);
    auto second = make_task(&twice, 8);
    flux_foundry::swap<decltype(&twice), int>(first, second);
    CHECK(first().value() == 16 && second().value() == 24);

    auto from = make_future_task(&twice, 21);
    auto result = from.get_future();
    auto intermediate = std::move(from);
    from();
    auto to = make_future_task(&twice, 4);
    to = std::move(intermediate);
    intermediate();
    to();
    to();
    CHECK(result.get().value() == 42);
    return true;
}

struct alignas(2 * CACHE_LINE_SIZE) over_aligned {
    explicit over_aligned(int n) noexcept : n(n) {}
    int n;
};

bool queues() {
    spsc_queue<int, 2> spsc;
    spsc.wait_and_emplace(19);
    CHECK(spsc.try_pop().get() == 19);
    mpsc_queue<over_aligned, 2> mpsc;
    CHECK(mpsc.try_emplace(29));
    CHECK(mpsc.try_pop().get().n == 29);
    spmc_deque<int, 2> deque;
    CHECK(!deque.try_pop_back());
    CHECK(deque.try_emplace(39));
    CHECK(deque.try_pop_back().get() == 39 && !deque.try_pop_back());
    return true;
}

using status = std::error_code;
using outcome = result_t<int, status>;
struct receiver {
    using value_type = outcome;
    outcome* result;
    void emplace(outcome&& value) noexcept { *result = std::move(value); }
};

bool status_nodes() {
    const auto blueprint = make_blueprint<int, status>()
        | then([](outcome&& r) noexcept { return outcome(value_tag, r.value() + 1); })
        | on_error([](outcome&& r) noexcept { return outcome(value_tag, r.error().value()); })
        | end([](outcome&& r) noexcept { return outcome(value_tag, r.value() * 2); });
    outcome actual(value_tag, 0);
    auto runner = make_fast_runner_view(blueprint, receiver{&actual});
    runner(20);
    CHECK(actual.has_value() && actual.value() == 42);
    runner(outcome(error_tag, status(21, std::generic_category())));
    CHECK(actual.has_value() && actual.value() == 42);

    flow_aggregator<outcome> slots;
    CHECK(slots.delegate_for<0>().emplace(value_tag, 42) && slots.is_all_ready());
    CHECK(get<0>(slots.value()).value() == 42);
    return true;
}

bool aggregate_nodes() {
    auto leaf = make_blueprint<int, status>() | end();
    auto held = make_lite_ptr<decltype(leaf)>(std::move(leaf));
    auto fail = [n = 1](flow_async_agg_err_t) mutable noexcept { return outcome(value_tag, -(n++)); };
    auto all = [n = 0](int value) mutable noexcept { return outcome(value_tag, value + ++n); };
    auto any = [n = 0](std::size_t, int value) mutable noexcept { return outcome(value_tag, value + ++n); };
    auto all_bp = await_when_all(all, fail, held) | end();
    auto all_fast_bp = await_when_all_fast(all, fail, held) | end();
    auto any_bp = await_when_any(any, fail, held) | end();
    auto any_fast_bp = await_when_any_fast(any, fail, held) | end();
    outcome actual(value_tag, 0);
    auto run = [&](auto& bp) {
        actual.emplace_value(0);
        make_fast_runner_view(bp, receiver{&actual})(41);
        return actual.has_value() && actual.value() == 42;
    };
    CHECK(run(all_bp) && run(all_fast_bp) && run(any_bp) && run(any_fast_bp));
    const auto original = async_submission_failed_error<flow_async_agg_err_t>::make();
    using input = typename decltype(all_bp)::I_t;
    auto cancellable = make_runner_view(all_bp, receiver{&actual});
    CHECK(cancellable(input(error_tag, original)));
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
    CHECK(actual.has_value() && actual.value() == -1);
#else
    CHECK(actual.has_error() && actual.error() == original);
#endif
    return true;
}

struct staged_task_arg {
    explicit staged_task_arg(int) noexcept {}
    staged_task_arg(const staged_task_arg&) = delete;
    staged_task_arg(staged_task_arg&&) noexcept(false);
};
struct staged_task_callable {
    outcome operator()(const staged_task_arg&) const noexcept { return outcome(value_tag, 0); }
};
using staged_task = task<staged_task_callable, staged_task_arg>;
#if !FLUX_FOUNDRY_HAS_EXCEPTIONS
static_assert(!std::is_constructible<staged_task, staged_task_callable, int>::value,
              "Strict task construction must also check the move into argument storage");
#endif

#if FLUX_FOUNDRY_HAS_EXCEPTIONS && FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
struct failure_marker {};
staged_task_arg::staged_task_arg(staged_task_arg&&) { throw failure_marker{}; }
struct throwing_move {
    explicit throwing_move(int input) { if (input == 0) throw failure_marker{}; }
    throwing_move(const throwing_move&) noexcept = default;
    throwing_move(throwing_move&&) { throw failure_marker{}; }
    throwing_move& operator=(const throwing_move&) noexcept = default;
};
struct call_with_arg {
    void operator()(const throwing_move&) const noexcept {}
};

template <typename F>
bool throws_expected(F f) {
    try { f(); }
    catch (const failure_marker&) { return true; }
    return false;
}

bool throwing_operations() {
    inplace_t<throwing_move> a(1), b(2);
    CHECK(throws_expected([&] { inplace_t<throwing_move> c(std::move(a)); }));
    CHECK(throws_expected([&] { b = std::move(a); }));
    CHECK(b.has_value());
    result_t<throwing_move, status> r(value_tag, 1);
    CHECK(throws_expected([&] { auto moved = std::move(r); (void)moved; }));
    CHECK(throws_expected([&] { (void)make_task(call_with_arg{}, throwing_move(1)); }));
    CHECK(throws_expected([] { (void)staged_task(staged_task_callable{}, 1); }));
    auto bp = make_blueprint<throwing_move>() | end();
    auto fast = make_fast_runner_view(bp);
    auto cancellable = make_runner_view(bp);
    CHECK(throws_expected([&] { fast(0); }));
    CHECK(throws_expected([&] { cancellable(0); }));
    return true;
}
#endif
}

int main() {
#if defined(FF_TEST_THROWING_STATUS_THEN) || defined(FF_TEST_THROWING_STATUS_ON_ERROR) || defined(FF_TEST_THROWING_STATUS_END)
    auto handler = [](outcome&& r) { return std::move(r); };
#if defined(FF_TEST_THROWING_STATUS_THEN)
    auto bp = make_blueprint<int, status>() | then(handler) | end();
#elif defined(FF_TEST_THROWING_STATUS_ON_ERROR)
    auto bp = make_blueprint<int, status>() | on_error(handler) | end();
#else
    auto bp = make_blueprint<int, status>() | end(handler);
#endif
    make_fast_runner_view(bp)(1);
#endif
    const bool basic = run_original_probe() == 0 && storage() && tasks() && queues() && status_nodes() && aggregate_nodes();
#if FLUX_FOUNDRY_HAS_EXCEPTIONS && FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
    return basic && throwing_operations() ? 0 : 1;
#else
    return basic ? 0 : 1;
#endif
}
