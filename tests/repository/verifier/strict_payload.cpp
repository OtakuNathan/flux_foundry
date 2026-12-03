#include "memory/either_t.h"
struct Error {
    int n;
    explicit Error(int x) noexcept : n(x) {}
    Error(const Error& x) noexcept(false) : n(x.n) {}
    Error(Error&& x) noexcept : n(x.n) {}
};
int main() {
    using B = flux_foundry::either_t<long, Error>;
    static_assert(!std::is_assignable<B&, const Error&>::value, "strict mode must not require a potentially throwing copy");
    B b(flux_foundry::to_first, 3L);
    b = Error(29);
    return b.has_first() || b.get_second().n != 29;
}
