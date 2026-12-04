#include "memory/inplace_t.h"
#include "memory/result_t.h"
#include "memory/lite_ptr.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <type_traits>
#include <utility>

namespace ff = flux_foundry;
namespace {
void check(bool ok, int line) {
    if (!ok) { std::fprintf(stderr, "container member check at %d\n", line); std::abort(); }
}
#define CHECK(e) check(bool(e), __LINE__)

struct Plain { int n; };
using I = ff::inplace_t<Plain>;
using E = ff::either_t<Plain, int>;
using V = ff::either_t<void, int>;
static_assert(!std::is_trivially_default_constructible<I>::value && !std::is_default_constructible<E>::value, "tags initialized");
static_assert(std::is_trivially_copy_constructible<I>::value && std::is_trivially_copy_assignable<I>::value, "plain box");
static_assert(std::is_trivially_copy_constructible<E>::value && std::is_trivially_copy_assignable<E>::value, "plain branches");
static_assert(std::is_trivially_copy_constructible<V>::value && std::is_trivially_copy_assignable<V>::value, "void adds no lifetime work");

struct CannotCopy {
    CannotCopy() = default;
    CannotCopy(const CannotCopy&) = delete;
    CannotCopy(CannotCopy&&) noexcept = default;
    CannotCopy& operator=(const CannotCopy&) noexcept = default;
    CannotCopy& operator=(CannotCopy&&) noexcept = default;
};
using C = ff::either_t<CannotCopy, int>;
static_assert(!std::is_copy_constructible<C>::value && !std::is_copy_assignable<C>::value, "opposite branch needs construction");
static_assert(!std::is_copy_assignable<ff::inplace_t<CannotCopy>>::value, "empty destination needs construction");

struct Weak {
    int n;
    explicit Weak(int v) noexcept : n(v) {}
    Weak(const Weak& x) noexcept(false) : n(x.n) {}
    Weak(Weak&& x) noexcept(false) : n(x.n) {}
    Weak& operator=(const Weak&) = delete;
    Weak& operator=(Weak&&) = delete;
};
using W = ff::inplace_t<Weak>;
static_assert(std::is_copy_constructible<W>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "construction needs no commit");
static_assert(std::is_move_constructible<W>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "independent move construction");
static_assert(!std::is_copy_assignable<W>::value && !std::is_move_assignable<W>::value, "no strong commit");

struct ThrowCopy {
    ThrowCopy() = default;
    ThrowCopy(const ThrowCopy&) noexcept(false) {}
    ThrowCopy(ThrowCopy&&) noexcept = default;
    ThrowCopy& operator=(const ThrowCopy&) noexcept = default;
};
using TC = ff::inplace_t<ThrowCopy>;
static_assert(std::is_copy_constructible<TC>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "strict copy construction");
static_assert(std::is_copy_assignable<TC>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "strict copy replacement");
static_assert(std::is_nothrow_move_constructible<TC>::value && std::is_nothrow_move_assignable<TC>::value, "independent nothrow move");
using TE = ff::either_t<ThrowCopy, int>;
static_assert(std::is_copy_assignable<TE>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "strict branch reconstruction");

struct ThrowValue { explicit ThrowValue(int) noexcept(false) {} };
template<class T, class = void> struct takes_int : std::false_type {};
template<class T> struct takes_int<T, ff::void_t<decltype(std::declval<T&>().emplace(1))>> : std::true_type {};
static_assert(takes_int<ff::inplace_t<ThrowValue>>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "strict emplacement");
struct ThrowMoveOnly {
    int n;
    explicit ThrowMoveOnly(int v) noexcept : n(v) {}
    ThrowMoveOnly(const ThrowMoveOnly&) = delete;
    ThrowMoveOnly(ThrowMoveOnly&& x) noexcept(false) : n(x.n) {}
    ThrowMoveOnly& operator=(ThrowMoveOnly&&) noexcept = default;
};
using M = ff::inplace_t<ThrowMoveOnly>;
using ME = ff::either_t<ThrowMoveOnly, int>;
static_assert(!std::is_copy_constructible<M>::value && !std::is_copy_assignable<ME>::value, "no copy fallback");
static_assert(std::is_move_constructible<M>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS) &&
              std::is_move_assignable<M>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "move-only box");
static_assert(std::is_move_constructible<ME>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS) &&
              std::is_move_assignable<ME>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "move-only branch");

struct alignas(64) Rebuild {
    int* live;
    int n;
    Rebuild(int& count, int v) noexcept : live(&count), n(v) { ++*live; }
    Rebuild(const Rebuild& x) noexcept : Rebuild(*x.live, x.n) {}
    Rebuild(Rebuild&& x) noexcept : Rebuild(*x.live, x.n) {}
    ~Rebuild() { --*live; }
    Rebuild& operator=(const Rebuild&) = delete;
    Rebuild& operator=(Rebuild&&) = delete;
};

void rebuild() {
    using B = ff::either_t<Rebuild, int>;
    using Void = ff::either_t<void, Rebuild>;
    static_assert(std::is_nothrow_copy_assignable<B>::value && std::is_nothrow_move_assignable<B>::value, "construct-only first");
    static_assert(std::is_nothrow_copy_assignable<Void>::value && std::is_nothrow_move_assignable<Void>::value, "construct-only second");
    int live = 0;
    {
        B a(ff::to_first, live, 42), b(ff::to_second, 7);
        b = a;
        CHECK(b.has_first() && b.get_first().n == 42 && live == 2);
        CHECK(reinterpret_cast<std::uintptr_t>(&b.get_first()) % alignof(Rebuild) == 0);
        a.get_first().n = 81;
        b = std::move(a);
        CHECK(b.has_first() && b.get_first().n == 81 && live == 2);
        B& self = b;
        b = self; b = std::move(self);
        CHECK(b.has_first() && b.get_first().n == 81 && live == 2);
        Void v(ff::to_first), u(ff::to_second, live, 13);
        v = u; CHECK(!v.has_first() && v.get_second().n == 13 && live == 4);
        Void c(v), m(std::move(c));
        CHECK(!m.has_first() && m.get_second().n == 13 && live == 6);
        v.emplace_first(); CHECK(v.has_first() && live == 5);
        v = std::move(m); CHECK(!v.has_first() && v.get_second().n == 13 && live == 6);
        Void first(ff::to_first); u = first;
        CHECK(u.has_first() && live == 5);
    }
    CHECK(live == 0);
    ff::inplace_t<CannotCopy> empty, target;
    empty.emplace(); auto moved = std::move(empty); target = std::move(moved);
    CHECK(target.has_value());
    C src(ff::to_first), dst(ff::to_second, 2);
    C moved_c(std::move(src)); dst = std::move(moved_c); CHECK(dst.has_first());
#if FLUX_FOUNDRY_HAS_EXCEPTIONS
    M source(33), target_m; M moved_m(std::move(source)); target_m = std::move(moved_m);
    CHECK(target_m && target_m.get().n == 33);
    ME first(ff::to_first, 18), second(ff::to_second, 0); ME move_e(std::move(first)); second = std::move(move_e);
    CHECK(second.has_first() && second.get_first().n == 18);
    W w(9); const W c(w); W m(std::move(w)); CHECK(c.get().n == 9 && m.get().n == 9);
#endif
}

void swaps_and_conversions() {
    using P = std::unique_ptr<int>;
    ff::inplace_t<P> s(P(new int(17)));
    ff::inplace_t<P, 2*sizeof(P)> t;
    ff::swap(s, t); CHECK(!s && t && *t.get() == 17);
    s.emplace(new int(25)); ff::swap(t, s);
    CHECK(t && *t.get() == 25 && s && *s.get() == 17);
    P taken = s.steal(); CHECK(!s && *taken == 17);
    ff::either_t<int, short> a(ff::to_first, 2);
    ff::either_t<long, unsigned> b(ff::to_second, 17u);
    b = a; CHECK(b.has_first() && b.get_first() == 2);
    a.emplace_second(short(6)); b = std::move(a);
    CHECK(!b.has_first() && b.get_second() == 6);
    ff::result_t<int, short> from(ff::error_tag, short(4));
    ff::result_t<long, short> to(ff::value_tag, 11L);
    to = from; CHECK(to.has_error() && to.error() == 4);
    from.emplace_value(8); to = std::move(from); CHECK(to.has_value() && to.value() == 8);
    ff::result_t<long, short> err(ff::error_tag, short(3));
    ff::swap(to, err); CHECK(err.has_value() && err.value() == 8 && to.has_error() && to.error() == 3);
    ff::result_t<void, int> ok, failed(ff::error_tag, 19);
    ff::swap(ok, failed); CHECK(failed.has_value() && ok.has_error() && ok.error() == 19);
    failed = ok; CHECK(failed.has_error() && failed.error() == 19);
    failed.emplace_value(); CHECK(failed.has_value());
}

// Two elements that hold state must stay distinct objects even when they share
// a type. Empty elements are the exemption: EBO may fold them onto one address,
// so no test may demand distinct addresses for empty elements of one type.
void stable_storage_distinguishes_elements() {
    ff::flat_storage<int, int> twins(1, 2);
    CHECK(&ff::get<0>(twins) != &ff::get<1>(twins));
    CHECK(ff::get<0>(twins) == 1 && ff::get<1>(twins) == 2);
    ff::get<0>(twins) = 7;
    CHECK(ff::get<0>(twins) == 7 && ff::get<1>(twins) == 2);
}

void elements_and_owners() {
    struct Empty {};
    using F = ff::flat_storage<Empty, Empty, int, Rebuild>;
    static_assert(std::is_same<decltype(ff::get<2>(std::declval<const F&>())), const int&>::value, "const slot");
    static_assert(std::is_same<decltype(ff::get<3>(std::declval<F&&>())), Rebuild&&>::value, "rvalue slot");
    int live = 0;
    {
        F f(Empty{}, Empty{}, 5, Rebuild(live, 3)); F copy(f);
        CHECK(live == 2);
        CHECK(ff::get<3>(copy).n == 3);
        // Elements carrying state must never overlap. Two empty elements of the
        // same type may share an address: an empty base class subobject of zero
        // size is allowed to sit at the same address as another subobject of
        // that same type, so EBO-combining them is conforming.
        CHECK(reinterpret_cast<std::uintptr_t>(&ff::get<2>(f)) !=
              reinterpret_cast<std::uintptr_t>(&ff::get<3>(f)));
        stable_storage_distinguishes_elements();
        ff::get<2>(copy) = 9; CHECK(ff::get<2>(f) == 5);
        CHECK(reinterpret_cast<std::uintptr_t>(&ff::get<3>(copy)) % alignof(Rebuild) == 0);
        ff::lite_ptr<Rebuild> p(ff::in_place, live, 71);
        auto shared = p; auto moved = std::move(shared);
        CHECK(!shared && moved == p && moved.use_count() == 2 && moved->n == 71 && live == 3);
        CHECK(reinterpret_cast<std::uintptr_t>(p.get()) % alignof(Rebuild) == 0);
        moved.release(); CHECK(p.use_count() == 1 && live == 3);
        p.release(); CHECK(!p && live == 2);
    }
    CHECK(live == 0);
}
} // namespace

int main() { rebuild(); swaps_and_conversions(); elements_and_owners(); }
