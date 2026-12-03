# FF value and ownership container audit

## Contract used for the probes

- `inplace_t<T>` starts empty (not trivially default constructed). Construction from arguments, `emplace`, copy/move construction and assignment into an empty box start a `T` lifetime; `destroy` is idempotent, `steal` returns a value and disengages. Assignment from empty disengages. Copying/moving a box needs the corresponding construction, not payload assignment. The strong replacement policy additionally needs a nonthrowing commit operation; where only destructive `emplace` is possible, failure leaves the box empty. A new box need not replace anything. The trivially-copyable plain case should retain trivial copy construction and assignment; trivial payload assignment alone is insufficient. Same- and mixed-storage swap exchange engagement and values. Get only when engaged.
- `either_t<T,U>` requires an explicit branch, exactly one live alternative, and a nothrow destruction and rollback path for `U`. `void` first means success without a payload. Tagged construction, copy/move and converting construction inspect only the source tag. Assignment must work for *both* destination tags: construct the source alternative and commit without losing the old state, not necessarily call its assignment operator. Copy/move capabilities are separate. Preserve trivial members where no lifetime work is needed. Failed construction creates no wrapper; failed strong replacement preserves the destination. `emplace_first/second` select a branch, swap exchanges branches/values, comparison checks tags before active values and may propagate comparison failure.
- `result_t` follows those rules with `value`/`error` observers and tags, default success only for void. Test the value container, not the separate flow-level exception channel. `flat_storage` has one independently indexed live element per slot, cv/ref-preserving access, memberwise (not transactional) copy/move and elementwise swap. `lite_ptr` copies share one allocation, moves transfer a reference, release of the last owner destroys once. Self-assignment is not release; replacing a handle must not invalidate a nested source before acquisition.
- Strict mode must not advertise an operation whose body requires a potentially throwing construction. A legal copy fallback from an rvalue counts as an available expression if it actually works. Self-copy/self-move of the guarded boxes are no-ops. Tests do not prescribe other moved-from payload values, read inactive objects, or pass dangling references into destructive emplacement. Payload assignment can throw independently of construction: distinguish wrappers that replace from storage that assigns elements.

## Baseline and confirmed findings

FF started clean at `aa5c545c6eeb6de5ef4f8da6822ef648b03350a2`. The supplied `cpp-special-member-probes` snapshot is pinned to `94735e9be0c6329aa8588ba522f461feb15e0a3a`; the **gzip archive itself** verified as `939f7fec03dfeee71cc0693a78abf07f703572408d9c4b22d3cbb4ee9d759479`. Before the fixes, its C++14 CTest suite passed **28/28**. In particular, the historical byte-assignment/rebuild failure did **not** reproduce with that fixture on this FF revision. A green fixture was the starting point, not evidence that every instantiation worked.

The independent reproducers are `test/container_members_contract.cpp` (compile-time capabilities **and** uses) and `test/container_failures_contract.cpp` (operation injection and state/lifetime checks). The former failed compilation and the latter failed at runtime on the unmodified headers. Representative GCC 14.2 results:

| Operation | Expected vs observed on baseline | Repair |
|---|---|---|
| `inplace_t` special members | `Weak` can copy/move construct but cannot commit a strong replacement: even `W c(w)` was deleted. Conversely strict traits for `ThrowCopy` reported copy construction and copy replacement available; the throwing move-only case also advertised an unusable transfer. | Separate construction from replacement and apply the mode's construction requirements to both assignment policy and deletion gate. |
| `inplace_t::emplace` in strict mode | Detecting `emplace(1)` with a potentially throwing constructor should yield false. Instead the exception specification instantiated `raw_inplace_storage_base<ThrowValue>::emplace_at` with **no matching function**. | Constrain both strong and destructive overloads at their public boundary. |
| `either_t` copy/move assignment | For a nothrow-constructible, nonassignable `Rebuild`, both first and void/second assignment were **deleted**. Conversely `CannotCopy` has a payload copy assignment but cannot construct the opposite branch; `is_copy_assignable` instantiated an invalid `assign`. In strict mode `ThrowCopy`'s nothrow payload assignment did not make branch construction safe. | Use construction plus strong replacement, for both the implementation and the reported capability. Ignore the absent first payload in the trivial-assignment test (`either_t<void,int>` failed `is_trivially_copy_assignable`). |
| Strict `either_t::swap` | Merely instantiating an either with an unswappable payload could fail `enable_if<false>` at the **class**, not remove `swap` from overload resolution. | Defer constraints to the member template. Opposite-tag swap also needs a safe transfer, not just a same-tag ADL swap. |
| Mixed-buffer `inplace_t` swap | `swap(s,t)` for two lengths and a `unique_ptr` produced “comparison between distinct pointer types” and attempted a **deleted copy constructor**. | No identity check is needed for distinct specializations. Move the payload, not the box expression whose `get()` returns an lvalue. |
| Converting either/result assignment | With both alternatives convertible, `b = a` failed “`either_storage_base<int, short int>` is an inaccessible base”; changing just one type in `result_t` gave “no match for `operator=`”. | Convert via public active accessors. Exclude identical wrappers, not identical individual alternatives. Check the destination's replacement policy. |
| `result_t` default/swap | `result_t<void,int> ok;` selected an inherited deleted constructor on GCC. Public `swap(result,result)` failed to convert its argument to an inaccessible `either_t` base (void and non-void). | Default the actual result special member; give derived void results a protected success construction. Forward swap inside result's access boundary. |
| `either_t` equality / inequality | A potentially throwing `operator==` still gave `noexcept(x == y) == true`, including void/second. The baseline C++14 and C++20 failure tests stopped at `CHECK(!noexcept(x == y) && !noexcept(a != b))` **before** injecting into a `noexcept` function. | Account for active comparisons (including conversion to bool); `!=` follows `==`. The candidate actually propagates the injected exception. |
| `flat_storage::swap` | Separate ADL probe printed `flat.swap noexcept=1 vs ADL=0`. A leaf can be movable without its payload's ADL swap being nothrow. Moreover a `type_list` has ordinary std swap traits in C++20. | Check the element operations that leaf swap actually calls. Verify propagation in exception mode and member unavailability in strict mode. |

To repeat the red tests without reverting the candidate, compile the new test sources with **only baseline headers** on the include path. For example, from FF in bash (`D` is disposable):

```sh
base=aa5c545c6eeb6de5ef4f8da6822ef648b03350a2
for f in $(git ls-files 'base/*.h' 'memory/*.h'); do
  mkdir -p "$D/baseline/${f%/*}"; git show "$base:$f" > "$D/baseline/$f"
done
c++ -std=c++14 -I"$D/baseline" -fsyntax-only test/container_members_contract.cpp  # fails
c++ -std=c++14 -I"$D/baseline" -fno-exceptions -DFLUX_FOUNDRY_NO_EXCEPTION_STRICT=1 \
  -fsyntax-only test/container_members_contract.cpp  # fails
c++ -std=c++14 -I"$D/baseline" test/container_failures_contract.cpp -o "$D/red"
(ulimit -c 0; "$D/red")  # fails the exception-specification check
```

## Additional failures found in independent verification

On the first candidate (`80757c6`), `PAL_BUILD_SCRATCH="$D" sh tests/repository/verifier/run-tests.sh` failed all 12 cases across C++14/20. The same read-only tests pass **12/12** after repair. `test/container_transfer_contract.cpp` also exercises these contracts in FF CTest, including rollback and the safe strict-mode fallback.

| Operation | Pre-repair evidence | Repaired invariant |
|---|---|---|
| Either copy commit | Copy assignment reported `noexcept=1` but called `Second(Second&)` after destroying the first payload; the throwing overload terminated the process. A deleted mutable overload also prevented rollback and cross-branch swap from compiling. | Use `const T&` for every transfer justified by a nothrow **const** copy, including staging, rollback, swap and raw replacement's copy assignment/construction. The commit remains nothrow. |
| Direct second-payload assignment | Strict mode admitted a potentially throwing `const Error&` copy, while exception mode omitted the staging overload. | Only exception mode admits the throwing transfer; stage before commit. In strict mode an rvalue can still bind a real nothrow const-copy fallback. |
| Same-buffer inplace swap | A copy-only payload with a throwing copy terminated inside `noexcept` swap. Its storage-base traits didn't describe moving the public box. | The member uses `std::swap` only when the box's actual rvalue construction and assignment are nothrow. Otherwise unqualified swap can use the standard potentially throwing fallback; the injected first-copy failure leaves both boxes unchanged. |
| Either free swap | Querying swappability of `either_t<Immobile,int>` caused a hard error in the free function's exception specification. | ADL overload participation requires a valid member swap; the trait is false in both standards and modes. |
| Inplace equality | Engaged equality reported `noexcept=1` even though converting its proxy result to `bool` threw and terminated. | Short-circuit on engagement; test the exact conversion used by the observer. Both `==` and `!=` reflect its exception behavior. |

### Explicit moves and void error assignment

The next candidate (`802cc2a`) passed the original 12 verifier cases, but failed all six new cases (three per language standard):

- **Opposite-branch swap:** a first payload with an explicit nothrow move and a throwing implicit copy printed `unexpected implicit copy` and terminated. Both move-first swap paths now directly construct the temporary using the move that justified the guarantee, before destroying the old first.
- **`inplace_t::steal`:** the same payload printed `steal noexcept=1` and terminated. Extraction now directly constructs the local and the result prvalue. The constraints model initializing the return object from that prvalue: before C++17 a further implicit transfer may be required. For this payload `noexcept` is now false in C++14 and true in C++20; strict C++14 rejects extraction. If initial construction fails the box is still engaged; if a return transfer fails after `destroy()`, it is empty. `test/container_transfer_contract.cpp` passed with `c++ -std=c++14 -fno-elide-constructors -I.` and with `-std=c++20` using the same flags.
- **Assigning an error to `result_t<void,E>`:** the advertised const-error copy failed to compile (`no match for operator=` in the void either base). Void second-payload assignment now delegates to `emplace_second` for both copy and move with mode-appropriate constraints. Injected copy and move failures preserve success or the previous live error; retry succeeds with balanced lifetimes. Strict mode still rejects an unsafe const copy and accepts an actual nothrow copy fallback from an rvalue.

The expanded read-only verifier command `PAL_BUILD_SCRATCH="$D" sh tests/repository/verifier/run-tests.sh` passed **18/18** after repair.

## Final matrix and reproduction

Linux, GCC/libstdc++ 14.2. Builds and fixture extraction were outside the worktree. Each regular row includes both compiler-enabled exceptions and strict `-fno-exceptions -DFLUX_FOUNDRY_NO_EXCEPTION_STRICT=1`.

| Suite | C++14 | C++20 | C++20 ASan + UBSan |
|---|---:|---:|---:|
| Frozen CMake project (payload controls, per-operation matrix, FF public API) | 28/28 | 28/28 | 28/28 |
| Focused FF CTest (three new contracts, allocation failure, ownership assignment, void recovery) | 12/12 | 12/12 | Three new contracts × both modes: 6/6 standalone runs |
| Existing DPDK fake-API ownership/transition CTests | 2/2 | not repeated | not run |

Failure injection is checked independently of the type traits. Examples: a failing copy/move into a void-first box must leave it first, and a failed second-to-second replacement must leave the old second live; retry must succeed. For the probes that throw **before** mutating their source, its tag and value must remain unchanged. Assignment-only failures must reach `flat_storage`'s selected element assignment (an earlier slot can already be updated), but the box/either may replace successfully without invoking it. Failed value emplacement is tested from empty/error and engaged/value, including the destructive-only box recovery case. Other controls cover explicit branch/engagement, self-assignment, moving a move-only value, distinct repeated empty slots, cv/ref access, 64-byte aligned branch/slot/allocation, shared counts, nested pointer assignment, last release and allocator failure/cleanup.

Commands below use the bound archive path as `ARCHIVE`, the candidate FF root as the current directory, and bash. No edits to the fixture project are needed.

```sh
D=$(mktemp -d); FF=$PWD
printf '%s  %s\n' 939f7fec03dfeee71cc0693a78abf07f703572408d9c4b22d3cbb4ee9d759479 "$ARCHIVE" | sha256sum -c - && tar -xf "$ARCHIVE" -C "$D"
for std in 14 20; do
  cmake -S "$D/probes" -B "$D/smp$std" -DSMP_FF_ROOT="$FF" -DCMAKE_CXX_STANDARD=$std
  cmake --build "$D/smp$std" -j4 && ctest --test-dir "$D/smp$std" --output-on-failure
  cmake -S . -B "$D/ff$std" -DCMAKE_CXX_STANDARD=$std -DCMAKE_CXX_EXTENSIONS=OFF \
    -DFLUX_FOUNDRY_ENABLE_DPDK=ON -DFLUX_FOUNDRY_BUILD_TESTS=ON
  names='container_members container_failures container_transfer allocation_failure ownership_assignment void_recovery'
  if test "$std" = 14; then names="$names dpdk_awaitable"; fi
  targets=(); for n in $names; do targets+=(flux_foundry_${n}_contract flux_foundry_${n}_contract_noexc); done
  cmake --build "$D/ff$std" -j3 --target "${targets[@]}"
  re=$(echo "$names" | tr ' ' '|'); ctest --test-dir "$D/ff$std" --output-on-failure -R "^(${re})_contract(_noexc)?$"
done
cmake -S "$D/probes" -B "$D/smp-san" -DSMP_FF_ROOT="$FF" -DCMAKE_CXX_STANDARD=20 \
  -DSMP_SANITIZERS=ON -DCMAKE_CXX_FLAGS=-fno-pie -DCMAKE_EXE_LINKER_FLAGS=-no-pie
cmake --build "$D/smp-san" -j3 && UBSAN_OPTIONS=halt_on_error=1 ctest --test-dir "$D/smp-san" --output-on-failure
for mode in exc strict; do
  flags=(); if test "$mode" = strict; then flags=(-fno-exceptions -DFLUX_FOUNDRY_NO_EXCEPTION_STRICT=1); fi
  for n in container_members container_failures container_transfer; do
    c++ -std=c++20 -I. "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
      -fno-omit-frame-pointer -no-pie test/${n}_contract.cpp -o "$D/san-$n-$mode" && "$D/san-$n-$mode"
  done
done
```

**By design and limits.** A strong second/error alternative needs a nothrow copy or move; that is not a missing overload. Flow-level exception handling uses `std::exception_ptr`; the existing strict flow tests use error codes. The lifetime ledger and sanitizers cover executed paths, not a formal proof of every raw-storage lifetime or overload. No blanket guarantee is inferred for arbitrary constructor arguments aliasing a subobject being replaced, throwing destructors, or unspecified moved-from payload contents. Initializer-list and aggregate overload combinations, arbitrary custom allocators/deleters, concurrent pointer publication, MSVC/other ABIs, relaxed no-exception mode and unrelated executor/pool behavior were not audited exhaustively. No hardware/EAL/PMD execution, device binding or networking changes.

**Review reference.** Review the repository candidate delta for `FF-ede5950e/repository` against `aa5c545c6eeb6de5ef4f8da6822ef648b03350a2`, including all three new `test/container_*_contract.cpp` files and this report. The first implementation checkpoint is `80757c6`; `802cc2a` includes the first repair, and the final repair delta is relative to verifier checkpoint `5fdfe26`. The verifier tests themselves were not edited. Only the isolated checkout was changed; no push, upstream integration, pin change, or unpacked fixture in the patch.
