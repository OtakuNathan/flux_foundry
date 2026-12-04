#include "memory/result_t.h"
#include "memory/inplace_t.h"

#include <cstdlib>
#include <utility>

namespace ff = flux_foundry;
namespace {
void check(bool ok) { if (!ok) std::abort(); }
struct Failure {};

// The only safe transfer is specifically construction from const T&.
struct ConstCopy {
    int n;
    explicit ConstCopy(int v) noexcept : n(v) {}
    ConstCopy(ConstCopy&) = delete;
    ConstCopy(const ConstCopy&) noexcept = default;
    ConstCopy(ConstCopy&&) noexcept(false) {
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
        throw Failure{};
#else
        std::abort();
#endif
    }
    friend void swap(ConstCopy& a, ConstCopy& b) noexcept { std::swap(a.n, b.n); }
};
struct ConstAssign {
    int n;
    explicit ConstAssign(int v) noexcept : n(v) {}
    ConstAssign& operator=(ConstAssign&) = delete;
    ConstAssign& operator=(const ConstAssign&) noexcept = default;
    ConstAssign& operator=(ConstAssign&&) = delete;
};
struct ThrowCopy {
    int n;
    explicit ThrowCopy(int v) noexcept : n(v) {}
    ThrowCopy(ThrowCopy&&) noexcept = default;
    ThrowCopy(const ThrowCopy&) noexcept(false) {
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
        throw Failure{};
#else
        std::abort();
#endif
    }
};

void commit_and_rollback() {
    using E = ff::either_t<int, ConstCopy>;
    const E src(ff::to_second, 42);
    E dst(ff::to_first, 7);
    static_assert(noexcept(dst = src), "commit by const copy");
    dst = src; dst = src;
    check(!src.has_first() && src.get_second().n == 42 && !dst.has_first() && dst.get_second().n == 42);
    E first(ff::to_first, 6);
    swap(first, dst);
    check(!first.has_first() && first.get_second().n == 42 && dst.has_first() && dst.get_first() == 6);
    ff::either_t<ConstCopy, int> a(ff::to_first, 5), b(ff::to_second, 8);
    swap(a, b); check(!a.has_first() && a.get_second() == 8 && b.has_first() && b.get_first().n == 5);
    ff::either_t<void, ConstCopy> ok(ff::to_first), err(ff::to_second, 9);
    swap(ok, err); check(!ok.has_first() && ok.get_second().n == 9 && err.has_first());
    ff::inplace_t<ConstAssign> i(1); i.emplace(5); check(i && i.get().n == 5);

    using B = ff::either_t<ThrowCopy, ConstCopy>;
    B box(ff::to_second, 11);
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
    const ThrowCopy value(19);
    bool threw = false;
    try { box.emplace_first(value); } catch (const Failure&) { threw = true; }
    check(threw && !box.has_first() && box.get_second().n == 11 && value.n == 19);
#endif
    box.emplace_first(31); check(box.has_first() && box.get_first().n == 31);
    ConstCopy source(25);
    using ErrorBox = ff::either_t<long, ThrowCopy>;
    static_assert(std::is_assignable<ErrorBox&, const ThrowCopy&>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "const copy admission");
    ErrorBox ed(ff::to_first, 7L);
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
    threw = false;
    try { ed = value; } catch (const Failure&) { threw = true; }
    check(threw && ed.has_first() && ed.get_first() == 7 && value.n == 19);
    threw = false;
    try { dst = std::move(source); } catch (const Failure&) { threw = true; }
    check(threw && dst.has_first() && dst.get_first() == 6 && source.n == 25);
#else
    static_assert(noexcept(dst = std::move(source)), "rvalue can bind the safe const copy");
    dst = std::move(source); check(!dst.has_first() && dst.get_second().n == 25 && source.n == 25);
#endif
    ed = ThrowCopy(4); check(!ed.has_first() && ed.get_second().n == 4);
    using R = ff::result_t<void, ThrowCopy>;
    static_assert(std::is_assignable<R&, const ff::error_t<ThrowCopy>&>::value == bool(FLUX_FOUNDRY_HAS_EXCEPTIONS), "void result copy admission");
#if !FLUX_FOUNDRY_HAS_EXCEPTIONS
    ff::result_t<void, ConstCopy> r;
    ff::error_t<ConstCopy> e(18);
    static_assert(noexcept(r = std::move(e)), "void result can use the safe const copy");
    r = std::move(e); check(r.has_error() && r.error().n == 18 && e.error().n == 18);
#endif
}

struct ExplicitMove : ThrowCopy {
    using ThrowCopy::ThrowCopy;
    explicit ExplicitMove(ExplicitMove&&) noexcept = default;
    ExplicitMove(const ExplicitMove&) = default;
    friend void swap(ExplicitMove& a, ExplicitMove& b) noexcept { std::swap(a.n, b.n); }
};

template<class Box, class = void> struct has_steal : std::false_type {};
template<class Box> struct has_steal<Box, ff::void_t<decltype(std::declval<Box&>().steal())>> : std::true_type {};

void explicit_transfers() {
    ff::either_t<ExplicitMove, int> a(ff::to_first, 12), b(ff::to_second, 5);
    a.swap(b); check(!a.has_first() && a.get_second() == 5 && b.has_first() && b.get_first().n == 12);
    ff::either_t<ExplicitMove, ConstCopy> c(ff::to_first, 21), d(ff::to_second, 51);
    c.swap(d); check(!c.has_first() && c.get_second().n == 51 && d.has_first() && d.get_first().n == 21);

    using Box = ff::inplace_t<ExplicitMove>;
#if FLUX_FOUNDRY_CPP_AT_LEAST(17)
    Box box(32);
    static_assert(noexcept(box.steal()), "guaranteed elision: only direct moves");
    check(box.steal().n == 32 && !box);
#elif FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
    Box box(32);
    static_assert(!noexcept(box.steal()), "pre-C++17 result transfer can copy");
    // With elision disabled, returning the prvalue invokes the throwing implicit copy.
    try { check(box.steal().n == 32); } catch (const Failure&) {}
    check(!box);
#else
    static_assert(!has_steal<Box>::value, "strict C++14 cannot promise elision");
#endif
}

struct Immobile { Immobile(const Immobile&) = delete; };
template<class Tag> struct StdAssociatedImmobile : Immobile {};
using Unswappable = ff::either_t<StdAssociatedImmobile<std::false_type>, int>;
static_assert(!std::is_move_constructible<Unswappable>::value, "no box move construction");
static_assert(!std::is_move_assignable<Unswappable>::value, "no box move assignment");
static_assert(!ff::is_swappable<Unswappable>::value, "no ADL swap or usable std::swap fallback");
static_assert(!ff::is_nothrow_swappable<Unswappable>::value, "unavailable swap is not noexcept");
static_assert(ff::is_nothrow_swappable<int>::value, "the ordinary std::swap fallback still works");

template<class Tag, bool Nothrow>
struct AdlOnly {
    int n;
    explicit AdlOnly(int v) noexcept : n(v) {}
    AdlOnly(const AdlOnly&) = delete;
    AdlOnly& operator=(const AdlOnly&) = delete;
    friend void swap(AdlOnly& a, AdlOnly& b) noexcept(Nothrow) { std::swap(a.n, b.n); }
};

template<bool Nothrow>
void adl_only_swap() {
    using T = AdlOnly<std::false_type, Nothrow>;
    static_assert(ff::is_swappable<T>::value, "a real ADL swap does not require moves");
    static_assert(ff::is_nothrow_swappable<T>::value == Nothrow, "preserve ADL noexcept");
    T a(1), b(2);
    using std::swap;
    swap(a, b);
    check(a.n == 2 && b.n == 1);
}
struct CopyOnly : ThrowCopy {
    using ThrowCopy::ThrowCopy;
    CopyOnly(const CopyOnly&) = default;
    CopyOnly(CopyOnly&&) = delete;
    CopyOnly& operator=(const CopyOnly& rhs) noexcept { n = rhs.n; return *this; }
};
struct Proxy {
    operator bool() const noexcept(false) {
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
        throw Failure{};
#else
        std::abort();
#endif
    }
};
struct Value { friend Proxy operator==(Value, Value) noexcept { return {}; } };
void observations() {
    ff::inplace_t<Value> a, b;
    static_assert(!noexcept(a == b) && !noexcept(a != b), "comparison includes bool conversion");
    check(a == b); a.emplace(); check(a != b);
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
    b.emplace(); bool threw = false;
    try { (void)(a == b); } catch (const Failure&) { threw = true; }
    check(threw);
    ff::inplace_t<CopyOnly> x(5), y(8);
    using std::swap;
    static_assert(!noexcept(swap(x, y)), "box transfer may throw");
    threw = false;
    try { swap(x, y); } catch (const Failure&) { threw = true; }
    check(threw && x && x.get().n == 5 && y && y.get().n == 8);
#endif
}
} // namespace
int main() {
    commit_and_rollback(); explicit_transfers(); observations();
    adl_only_swap<true>(); adl_only_swap<false>();
}
