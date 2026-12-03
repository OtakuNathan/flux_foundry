#include "memory/inplace_t.h"
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <utility>

struct CopyFailure {};
struct Payload {
    int n;
    explicit Payload(int v) noexcept : n(v) {}
    Payload(const Payload&) { std::fputs("injected copy failure during swap\n",stderr); throw CopyFailure{}; }
    Payload(Payload&&) = delete;
    Payload& operator=(const Payload&) noexcept = default;
};
int main() {
    std::set_terminate([]{std::_Exit(85);});
    using Box = flux_foundry::inplace_t<Payload>;
    Box x(1), y(7);
    using std::swap;
    std::fprintf(stderr,"unqualified swap noexcept=%d\n",noexcept(swap(x,y)));
    try { swap(x,y); }
    catch (const CopyFailure&) { return !(x && y && x.get().n == 1 && y.get().n == 7); }
    return !(x && y && x.get().n == 7 && y.get().n == 1);
}
