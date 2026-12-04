#include "memory/inplace_t.h"
#include "memory/result_t.h"
#include "memory/flat_storage.h"

#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <utility>

namespace ff = flux_foundry;
namespace {
void require(bool ok, int line) {
    if (!ok) { std::fprintf(stderr, "container failure check at %d\n", line); std::abort(); }
}
#define CHECK(e) require(bool(e), __LINE__)

#if FLUX_FOUNDRY_HAS_EXCEPTIONS
struct Failure {};
template<class F> void must_throw(F f) {
    try { f(); } catch (const Failure&) { return; }
    CHECK(false);
}
enum class Op { none, value, copy, move, copy_assign, move_assign };
struct Counts { Op fail = Op::none; int live = 0, started = 0, ended = 0, attempts = 0; };
template<Op MayThrow>
struct Probe {
    Counts* c;
    int n;
    void hit(Op op) {
        if (MayThrow == op && c->fail == op) { ++c->attempts; throw Failure{}; }
    }
    Probe(Counts& l, int v) noexcept(MayThrow != Op::value) : c(&l), n(v) { hit(Op::value); ++c->live; ++c->started; }
    Probe(const Probe& x) noexcept(MayThrow != Op::copy) : c(x.c), n(x.n) { hit(Op::copy); ++c->live; ++c->started; }
    Probe(Probe&& x) noexcept(MayThrow != Op::move) : c(x.c), n(x.n) { hit(Op::move); ++c->live; ++c->started; }
    Probe& operator=(const Probe& x) noexcept(MayThrow != Op::copy_assign) { hit(Op::copy_assign); n = x.n; return *this; }
    Probe& operator=(Probe&& x) noexcept(MayThrow != Op::move_assign) { hit(Op::move_assign); n = x.n; return *this; }
    ~Probe() { --c->live; ++c->ended; }
};

// With one throwing transfer and one safe transfer, the error branch still has a rollback path.
template<bool Move> void second_transfer() {
    constexpr Op op = Move ? Op::move : Op::copy;
    using V = ff::either_t<void, Probe<op>>;
    static_assert(std::is_nothrow_copy_constructible<V>::value == Move && std::is_nothrow_move_constructible<V>::value != Move, "ctor path");
    static_assert(std::is_nothrow_copy_assignable<V>::value == Move && std::is_nothrow_move_assignable<V>::value != Move, "assignment constructs");
    Counts l;
    {
        V src(ff::to_second, l, 11), dst(ff::to_first);
        l.fail = op;
        must_throw([&] { if (Move) { V v(std::move(src)); } else { V v(src); } });
        auto assign = [&] { if (Move) dst = std::move(src); else dst = src; };
        must_throw(assign);
        CHECK(dst.has_first() && !src.has_first() && src.get_second().n == 11 && l.live == 1 && l.attempts == 2);
        dst.emplace_second(l, 4); must_throw(assign);
        CHECK(!dst.has_first() && dst.get_second().n == 4 && !src.has_first() && src.get_second().n == 11 && l.live == 2 && l.attempts == 3);
        l.fail = Op::none; assign(); CHECK(!dst.has_first() && dst.get_second().n == 11 && l.live == 2);
    }
    CHECK(!l.live && l.started == l.ended);
}

template<bool Move> void void_result_error_assignment() {
    constexpr Op op = Move ? Op::move : Op::copy;
    using P = Probe<op>;
    Counts l;
    {
        ff::result_t<void, P> r;
        ff::error_t<P> err(l, 42);
        const auto& src = err;
        auto assign = [&] { if (Move) r = std::move(err); else r = src; };
        static_assert(noexcept(r = std::move(err)) != Move && noexcept(r = src) == Move, "direct error transfer");
        l.fail = op;
        must_throw(assign); CHECK(r.has_value() && src.error().n == 42 && l.live == 1);
        r.emplace_error(l, 7);
        must_throw(assign); CHECK(r.has_error() && r.error().n == 7 && src.error().n == 42 && l.live == 2 && l.attempts == 2);
        l.fail = Op::none; assign(); CHECK(r.has_error() && r.error().n == 42 && l.live == 2);
    }
    CHECK(l.live == 0 && l.started == l.ended);
}

template<bool Move> void assignment_only() {
    constexpr Op op = Move ? Op::move_assign : Op::copy_assign;
    using P = Probe<op>; using F = ff::flat_storage<int, P>;
    using I = ff::inplace_t<P>; using E = ff::either_t<P, int>;
    static_assert(std::is_nothrow_copy_assignable<F>::value == Move && std::is_nothrow_move_assignable<F>::value != Move, "per-element assignment");
    static_assert(std::is_nothrow_copy_assignable<I>::value && std::is_nothrow_move_assignable<I>::value, "box can reconstruct");
    static_assert(std::is_nothrow_copy_assignable<E>::value && std::is_nothrow_move_assignable<E>::value, "either can reconstruct");
    Counts l;
    {
        F a(1, P(l, 71)), b(2, P(l, 9)); l.fail = op;
        auto assign = [&] { if (Move) b = std::move(a); else b = a; };
        must_throw(assign);
        CHECK(ff::get<0>(b) == 1 && ff::get<1>(b).n == 9 && ff::get<1>(a).n == 71 && l.live == 2);
        I i(l, 81), j(l, 10); E e(ff::to_first, l, 72), f(ff::to_first, l, 4);
        if (Move) { j = std::move(i); f = std::move(e); } else { j = i; f = e; }
        CHECK(j && j.get().n == 81 && f.has_first() && f.get_first().n == 72 && l.attempts == 1 && l.live == 6);
        l.fail = Op::none; assign(); CHECK(ff::get<1>(b).n == 71);
    }
    CHECK(!l.live && l.started == l.ended);
}

void emplacement() {
    Counts l;
    using P = Probe<Op::value>;
    {
        ff::result_t<P, int> r(ff::error_tag, 42);
        ff::inplace_t<P> i;
        l.fail = Op::value;
        must_throw([&] { r.emplace_value(l, 3); }); must_throw([&] { i.emplace(l, 9); });
        CHECK(r.has_error() && r.error() == 42 && !i && !l.live);
        l.fail = Op::none; r.emplace_value(l, 3); i.emplace(l, 9);
        l.fail = Op::value;
        must_throw([&] { r.emplace_value(l, 31); }); must_throw([&] { i.emplace(l, 91); });
        CHECK(r.has_value() && r.value().n == 3 && i && i.get().n == 9 && l.live == 2 && l.attempts == 4);
        r.emplace_error(2); i.destroy(); i.destroy(); CHECK(r.has_error() && r.error() == 2 && !i && !l.live);
    }
    CHECK(l.started == l.ended);
}
struct Fragile {
    int n;
    explicit Fragile(int v) : n(v) { if (v < 0) throw Failure{}; }
    Fragile(const Fragile&) = delete;
    Fragile(Fragile&&) = delete;
};
void destructive_emplace() {
    ff::inplace_t<Fragile> i(10); must_throw([&] { i.emplace(-1); }); CHECK(!i);
    i.emplace(20); CHECK(i && i.get().n == 20);
}
#endif

struct Effect {
    int n;
    friend bool operator==(Effect, Effect) noexcept(false) {
#if FLUX_FOUNDRY_HAS_EXCEPTIONS
        throw Failure{};
#else
        return true;
#endif
    }
    friend void swap(Effect& a, Effect& b) noexcept(false) {
#if FLUX_FOUNDRY_HAS_EXCEPTIONS
        (void)a;
        (void)b;
        throw Failure{};
#else
        std::swap(a.n, b.n);
#endif
    }
};
template<class T, class = void> struct has_swap : std::false_type {};
template<class T> struct has_swap<T, ff::void_t<decltype(std::declval<T&>().swap(std::declval<T&>()))>> : std::true_type {};
void throwing_observers() {
    ff::either_t<Effect, int> x(ff::to_first, Effect{3}), y(ff::to_second, 2);
    ff::either_t<void, Effect> a(ff::to_first), b(ff::to_second, Effect{7});
    CHECK(x != y && a != b);
    CHECK(!noexcept(x == y) && !noexcept(a != b));
    using F = ff::flat_storage<Effect>;
    CHECK(has_swap<F>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS));
#if FLUX_FOUNDRY_HAS_EXCEPTIONS
    F p(Effect{3}), q(Effect{4}); CHECK(!noexcept(p.swap(q)));
    must_throw([&] { (void)(x == x); }); must_throw([&] { (void)(b != b); });
    must_throw([&] { p.swap(q); }); CHECK(ff::get<0>(p).n == 3 && ff::get<0>(q).n == 4);
#else
    Effect p{3}, q{4};
    CHECK(!noexcept(swap(p, q)));
    swap(p, q); // The payload supports ADL swap, but strict flat_storage rejects it.
    CHECK(p.n == 4 && q.n == 3);
#endif
}
} // namespace

int main() {
#if FLUX_FOUNDRY_HAS_EXCEPTIONS
    second_transfer<false>(); second_transfer<true>(); assignment_only<false>(); assignment_only<true>();
    void_result_error_assignment<false>(); void_result_error_assignment<true>();
    emplacement(); destructive_emplace();
#endif
    throwing_observers();
}
