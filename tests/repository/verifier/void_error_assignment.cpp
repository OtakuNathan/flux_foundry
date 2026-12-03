#include "memory/result_t.h"
struct CopyFailure {};
struct Error {
    int n;
    static bool fail;
    explicit Error(int v) noexcept : n(v) {}
    Error(const Error& e) : n(e.n) { if (fail) throw CopyFailure{}; }
    Error(Error&&) noexcept = default;
};
bool Error::fail = false;
int main() {
    const flux_foundry::error_t<Error> e(42);
    flux_foundry::result_t<void, Error> r;
    Error::fail = true;
    try { r = e; return 1; } catch (const CopyFailure&) {}
    if (!r.has_value() || e.error().n!=42) return 1;
    Error::fail = false;
    r = e;
    return !r.has_error() || r.error().n!=42 || e.error().n!=42;
}
