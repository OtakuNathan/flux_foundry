#include "memory/either_t.h"
struct Immobile {
    Immobile() = default;
    Immobile(const Immobile&) = delete;
    ~Immobile() noexcept {}
};
int main() {
    using Box = flux_foundry::either_t<Immobile, int>;
    static_assert(!flux_foundry::is_swappable<Box>::value, "public ADL swap must be detectable as unavailable");
    Box x(flux_foundry::to_first);
    return !x.has_first();
}
