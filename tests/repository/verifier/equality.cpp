#include "memory/inplace_t.h"
#include <cstdio>
#include <cstdlib>
#include <exception>

struct ComparisonFailure {};
struct Answer { operator bool() const { throw ComparisonFailure{}; } };
struct Payload { int n; friend Answer operator==(const Payload&, const Payload&) noexcept { return {}; } };
int main() {
    std::set_terminate([]{std::_Exit(84);});
    flux_foundry::inplace_t<Payload> a(Payload{4}), b;
    if (a==b || !(b==b)) return 1;
    std::fprintf(stderr,"inplace equality noexcept=%d, boolean comparison noexcept=%d\n",noexcept(a==a),noexcept(bool(a.get()==a.get())));
    try { (void)(a==a); } catch(const ComparisonFailure&) { return 0; }
    return 1;
}
