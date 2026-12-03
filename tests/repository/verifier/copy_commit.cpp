#include "memory/either_t.h"
#include <cstdio>
#include <cstdlib>
#include <exception>

struct Second {
    int n;
    explicit Second(int v) noexcept : n(v) {}
    Second(const Second& s) noexcept : n(s.n) {}
    Second(Second&& s) noexcept(false) : n(s.n) {}
    Second(Second&) { std::fputs("unsafe mutable-source constructor during copy commit\n", stderr); throw 1; }
};
int main() {
    using E = flux_foundry::either_t<int, Second>;
    static_assert(std::is_nothrow_copy_constructible<Second>::value, "valid rollback via const copy");
    static_assert(std::is_copy_assignable<E>::value, "has a construction and a safe commit");
    std::set_terminate([]{std::_Exit(83);});
    const E src(flux_foundry::to_second, 42);
    E dst(flux_foundry::to_first, 17);
    std::fprintf(stderr,"copy assignment noexcept=%d\n", noexcept(dst=src));
    dst = src;
    return dst.has_first() || src.has_first() || dst.get_second().n != 42 || src.get_second().n != 42;
}
