#include "memory/either_t.h"
#include "memory/inplace_t.h"
#include <cstdio>
#include <cstdlib>
#include <exception>

struct CopyFailure {};
struct Payload {
    int value;
    explicit Payload(int n) noexcept : value(n) {}
    explicit Payload(Payload&& x) noexcept : value(x.value) {}
    Payload(const Payload&) { std::fputs("unexpected implicit copy\n", stderr); throw CopyFailure{}; }
    friend void swap(Payload& a, Payload& b) noexcept { std::swap(a.value, b.value); }
};

#ifdef CHECK_STEAL
// A restricted API can decline to offer extraction when returning by value
// would need an unsafe implicit construction. It must not promise noexcept
// and then terminate when invoked on a valid, engaged box.
template<class B> auto check_steal(B& b, int) -> decltype(b.steal(), int{}) {
    std::fprintf(stderr, "steal noexcept=%d\n", noexcept(b.steal()));
    try { return b.steal().value != 31 || b.has_value(); }
    catch (const CopyFailure&) { return 0; }
}
template<class B> int check_steal(B&, long) { return 0; }
#endif
int main() {
    static_assert(std::is_nothrow_move_constructible<Payload>::value, "safe direct move");
    std::set_terminate([]{std::_Exit(78);});
#ifdef CHECK_STEAL
    flux_foundry::inplace_t<Payload> b(31);
    return check_steal(b, 0);
#else
    using E = flux_foundry::either_t<Payload, int>;
    E a(flux_foundry::to_first, 31), b(flux_foundry::to_second, 5);
    a.swap(b);
    return a.has_first() || a.get_second()!=5 || !b.has_first() || b.get_first().value!=31;
#endif
}
