# <img src="logo_thumbnail.jpg" width="50" height="50" valign="middle"/> flux_foundry

> Lightweight C++14 foundations for async flow orchestration, lock-free queues, and low-level memory building blocks.

## ✨ Overview

`flux_foundry` is a **header-only** C++14 library that combines:

- ⚡ Low-overhead flow pipeline execution (`flow_runner`, `flow_fast_runner`)
- 🔁 Flow DSL operators (`transform`, `then`, `on_error`, `catch_exception`, `via`, `await`, `await_when_all`, `await_when_any`, `await_when_all_fast`, `await_when_any_fast`)
- 🧠 Memory/data primitives (`result_t`, `either_t`, `flat_storage`, `lite_ptr`, `inplace_t`, `pooling allocator`)
- 🧵 Queue/executor infrastructure (`spsc/mpsc/mpmc/spmc`, `simple_executor`, `gsource_executor`, `uv_executor`)
- 🔌 Optional awaitable adapters for application-owned io_uring rings and DPDK RX queues

The project is tuned for predictable behavior and explicit contracts under concurrency.

## Choose an entry point

| Your task | Start with |
| --- | --- |
| A flow needs cancellation | Use `make_runner` with a shared blueprint, or `make_runner_view` to borrow one. Both provide cooperative cancellation through a `flow_controller`. |
| Repeated normal runners spend time allocating controllers | Opt into [pooled controller storage](docs/controller_pool.md) with `make_runner(std::allocator_arg, pooled_controller_allocator<>{}, ...)`; external cancellation handles still own the controller until their last release. |
| A synchronous calculation needs no cancellation | `make_fast_runner_view` for a borrowed blueprint, or `make_fast_runner` to own it. Fast runners omit the cancellation controller. |
| An async flow needs no cancellation | Fast runners also support async steps. Choose ordinary or fast awaitables according to the backend's lifecycle guarantees; see the [fast async contracts](#fast-async-lane). |
| Map a successful value | `transform`: nonthrowing callback; upstream errors pass through. |
| Return a result or adapt a throwing operation | `then`: receives a `result` **on success only**; upstream errors pass through. Use `on_error` / `catch_exception` for recovery. |
| Use status codes without exceptions | Choose an explicit error type, nonthrowing callbacks, and a consistent no-exception build. Compiler-enabled `then` exception adaptation needs an exception-compatible error type. |

See [runner/node selection and a complete synchronous status-code
example](docs/synchronous_hot_path.md) for ownership, error semantics, and GCC/Clang
build commands. The relevant `static_assert` diagnostics describe required
signatures and error hooks. Measured overhead depends on application adapters,
inlining, and build configuration; an exception-enabled build does not imply a
fixed penalty. See the guide's [performance notes](docs/synchronous_hot_path.md#reading-performance-results).
For an application combining runtime access, flow computation, and state
permissions, see the [Portal + FF + lease replay example](https://github.com/OtakuNathan/portal/blob/main/docs/replay_composition.md).

## 🧪 Project Status
`flux_foundry` is currently an experimental / dogfooding-stage personal systems project. It has not yet been integrated into an external production codebase. The repository focuses on validating the design through focused tests, stress probes, benchmarks, sanitizers, and abstract protocol models. APIs and internal contracts may still evolve.

## 🎯 Positioning

- `flux_foundry` is built for low-latency C++ systems where predictable behavior, explicit concurrency contracts, and composable flow semantics matter more than beginner ergonomics.
- Best-fit scenarios: systems infrastructure, trading/market-data style pipelines, and custom backend integration (for example io_uring/DPDK-style poll loops via awaitable + executor contracts).
- Hot-path focus: fast runners support both inline computation and asynchronous flows; [measured callback/coroutine comparisons](#-benchmark-snapshots) cover throughput, tail latency, and CPU cost.
- Tradeoff: the library expects strong C++ template/concurrency fluency; it is a power-user DSL, not a beginner abstraction layer.

## 🧩 Components

| Module | Main files                                                                                                               | What it provides |
|---|--------------------------------------------------------------------------------------------------------------------------|---|
| `flow/` | `flow_node.h`, `flow_blueprint.h`, `flow_runner.h`, `flow_async_aggregator.h`, `flow_awaitable.h`                        | Pipeline DSL (`transform/then/on_error/catch_exception/via/await`), node graph flattening, async steps, `when_all/when_any`, cancel/error propagation |
| `extension/` | `external_async_awaitable.h`, `cuda_awaitable.h`, `io_uring_awaitable.h`, `dpdk_awaitable.h` | Generic external-async contract, CUDA compatibility alias, and awaitables attached to application-owned io_uring / DPDK resources |
| `executor/` | `simple_executor.h`, `gsource_executor.h`, `uv_executor.h` | MPSC single-consumer executor, GLib source-backed executor, bounded libuv loop executor |
| `utility/` | `concurrent_queues.h`, `callable_wrapper.h`, `back_off.h`                                                                | Lock-free queues, callable type-erasure with SBO, backoff policies |
| `task/` | `task_wrapper.h`, `future_task.h`                                                                                        | Task wrappers and future-related task abstraction |
| `memory/` | `result_t.h`, `either_t.h`, `flat_storage.h`, `lite_ptr.h`, `inplace_t.h`, `padded_t.h`, `hazard_ptr.h`, `pooling.h` | Result/error transport, tagged unions, storage composition, smart pointer, inplace construction helpers, padding/alignment primitives |
| `base/` | `traits.h`, `type_erase_base.h`, `inplace_base.h`, `type_utility.h`                                                      | Traits/macros and low-level reusable base utilities |

## 🚀 Quick Start (CMake)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DFLUX_FOUNDRY_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Linux GLib integration is optional. Enable it to expose the
`flux_foundry::gsource_executor` component target with transitive GLib flags:

```bash
cmake -S . -B build -DFLUX_FOUNDRY_ENABLE_GSOURCE_EXECUTOR=ON
```

For the optional libuv component, configure with
`-DFLUX_FOUNDRY_ENABLE_UV_EXECUTOR=ON` and link `flux_foundry::uv_executor`.
It schedules onto a caller-owned loop with bounded admission and asynchronous
draining close. See [libuv executor contracts and examples](docs/uv_executor.md).

For awaitables attached to an application-owned io_uring or DPDK RX queue,
enable `FLUX_FOUNDRY_ENABLE_IO_URING` / `FLUX_FOUNDRY_ENABLE_DPDK` and link
`flux_foundry::io_uring` / `flux_foundry::dpdk`. The host drives submission and
completion; the adapters do not create worker threads or own the ring, EAL, or
ports. See [I/O attachment contracts and examples](docs/io_attachments.md).

The [awaitable identity pool](docs/identity_pool.md) batches cross-thread
returns to the allocating thread and adopts late returns after that thread exits.
It is enabled by default; define `FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL=0` to use
the previous awaitable allocation policy. Each owner has a TLS pointer array on the
releasing thread, so interleaved returns can form full batches independently.
Set `FLUX_FOUNDRY_AWAITABLE_POOL_ROUTE_COUNT` to 1 or 4 to use a smaller fixed
set of outgoing lanes.

The [lifecycle and batching experiments](bench/optimization_pass/README.md)
provide matched controls for continuation SBO, child blueprint ownership,
controller storage, executor drain/wake costs, identity routing and terminal-only
I/O adapters. See [flow storage notes](docs/flow_optimization_notes.md) for the
ownership invariants behind the default flow changes. Batch UV submission and
the public `await_io_uring_fast` / `await_dpdk_rx_fast` factories are explicit
choices documented in the backend guides above.

Install the header-only package into a prefix:

```bash
cmake -S . -B build -DFLUX_FOUNDRY_BUILD_TESTS=OFF \
  -DCMAKE_INSTALL_PREFIX=/your/prefix
cmake --install build
```

Consume it from another CMake project:

```cmake
find_package(flux_foundry 0.1 CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE flux_foundry::flux_foundry)
```

Run specific suites:

```bash
ctest --test-dir build -C Release -L smoke  --output-on-failure
ctest --test-dir build -C Release -L stress --output-on-failure
ctest --test-dir build -C Release -L perf   --output-on-failure
ctest --test-dir build -C Release -L demo   --output-on-failure
```

## ✅ CI

GitHub Actions workflow: `.github/workflows/ci.yml`

- OS/compiler matrix: `ubuntu-latest` with GCC and Clang, plus `windows-latest` with MSVC
- Build: CMake + C++14, with warnings-as-errors on Linux
- Test gates: `ctest -L smoke` and `ctest -L stress`
- ThreadSanitizer stress runs nightly on GitHub Actions and can also be triggered manually.

Deterministic lifecycle, allocation-failure, and executor contract tests supplement
these suites. Linux CI also runs ASan/UBSan and optional GLib runtime checks.
See [`test/README.md`](test/README.md) for coverage, commands, and limitations.

## 🛠 Flow DSL at a glance

```cpp
#include "flow/flow.h"

using namespace flux_foundry;
using E = std::exception_ptr;

struct inline_executor {
    void dispatch(task_wrapper_sbo t) noexcept { t(); }
};

struct plus_one_awaitable final : awaitable_base<plus_one_awaitable, int, E> {
    using async_result_type = result_t<int, E>;
    int v;

    explicit plus_one_awaitable(async_result_type&& in) noexcept
        : v(in.has_value() ? in.value() : 0) {}

    int submit() noexcept {
        this->resume(async_result_type(value_tag, v + 1));
        return 0;
    }

    void cancel() noexcept {}
};

int main() {
    inline_executor ex;

    auto bp = make_blueprint<int>()
        | transform([](int x) noexcept { return (x ^ 0x5a5a5a5a) + (x >> 3); })
        | then([](result_t<int, E>&& in) noexcept -> result_t<int, E> {
            if (!in.has_value()) {
                return result_t<int, E>(error_tag, std::move(in).error());
            }
            return result_t<int, E>(value_tag, in.value() * 2);
        })
        | on_error([](result_t<int, E>&&) noexcept -> result_t<int, E> {
            return result_t<int, E>(value_tag, -1); // recover from non-exception errors
        })
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
        | catch_exception<std::runtime_error>([](const std::runtime_error&) noexcept {
            return -2; // recover from std::runtime_error
        })
#endif
        | await<plus_one_awaitable>(&ex)
        | end();

    auto bp_ptr = make_lite_ptr<decltype(bp)>(std::move(bp));
    auto runner = make_runner(bp_ptr);
    runner(1);
}
```

### Runtime-sized groups

Use one child blueprint for a runtime-sized vector of inputs. The parent blueprint
can run multiple batches with different lengths and concurrency limits.

```cpp
using namespace flux_foundry;
using E = flow_async_agg_err_t;
auto child = make_blueprint<int, E>() | transform([](int x) noexcept { return x / 2; }) | end();
using BP = decltype(child);
using batch = dynamic_batch<BP>;
using group = dynamic_when_all_settled<BP>;
auto parent = make_blueprint<batch, E>() | await<group>() | end();
batch jobs{make_lite_ptr<BP>(std::move(child)), {2, 4, 6, 8}, 2};
// Pass std::move(jobs) to the parent runner. The receiver takes group::async_result_type.
```

- `dynamic_when_all_settled` returns every child receipt in input order.
  On group success, inspect `r.value()[i].has_value()` before reading the value or error.
- `dynamic_when_all` stops admission on the first observed failure, requests cancellation
  of launched children and joins their logical receipts before reporting the failing index.
  Both all variants succeed with zero inputs.
- `dynamic_when_any` selects the first success, requests cancellation of the other
  children and exposes only `r.value().winner()` and `r.value().get()`. It fails if
  all children fail or the batch is empty. Cancellation cannot undo external effects.
  Backends may still finish after the parent receives its result.

Width defaults to unlimited. Zero width and an empty blueprint handle fail submission.
Each logical completion frees a slot in the window. Refills can run on the completing
thread, so use an explicit executor in the child for affinity. Inline work can run
serially. Storage is O(input count) for controllers and receipts. Keep the result
alive while accessing its slots. Child inputs must be non-void and both inputs and
receipts must support nonthrowing moves. Use the FF aggregation error channel.

For batches that do not need cancellation, use `dynamic_when_all_fast<BP>`,
`dynamic_when_any_fast<BP>` or `dynamic_when_all_settled_fast<BP>` in the same
`await<group>()` node. The batch, width and result interfaces stay the same.
Fast groups run children with fast runners and store no per-child controller.
They do not register a cancellation handler, even with a normal parent runner.

- Fast all stops launching on the first observed failure and waits for every
  started child to finish before reporting the failing index.
- Fast any returns the first success. Already started children continue running.
  Keep external resources they use alive until those children finish.
- Fast settled collects every receipt in input order.

See [the contract test](test/dynamic_group_contract.cpp) for a move-only payload
example and [the model checks](test/model/README.md) for lifecycle verification.

### `await_when_all` minimal demo (compilable)

```cpp
#include "flow/flow.h"
#include <cstdio>
#include <utility>

using namespace flux_foundry;
using E = flow_async_agg_err_t;
using out_t = result_t<int, E>;

struct print_receiver {
    using value_type = out_t;

    void emplace(value_type&& r) noexcept {
        if (r.has_value()) {
            std::printf("when_all value=%d\n", r.value());
        } else {
            std::printf("when_all error\n");
        }
    }
};

int main() {
    auto leaf1 = make_blueprint<int>()
        | transform([](int x) noexcept { return x + 10; })
        | end();

    auto leaf2 = make_blueprint<int>()
        | transform([](int x) noexcept { return x + 20; })
        | end();

    auto p1 = make_lite_ptr<decltype(leaf1)>(std::move(leaf1));
    auto p2 = make_lite_ptr<decltype(leaf2)>(std::move(leaf2));

    auto bp = await_when_all(
        [](int a, int b) noexcept {
            return out_t(value_tag, a + b);
        },
        [](flow_async_agg_err_t e) noexcept {
            return out_t(error_tag, std::move(e));
        },
        p1,
        p2)
        | end();

    auto bp_ptr = make_lite_ptr<decltype(bp)>(std::move(bp));
    auto runner = make_runner(bp_ptr, print_receiver{});
    runner(1, 2); // prints: when_all value=33
}
```

### `await_when_any` minimal demo (compilable)

```cpp
#include "flow/flow.h"
#include <cstdio>
#include <utility>

using namespace flux_foundry;
using E = flow_async_agg_err_t;
using out_t = result_t<int, E>;

struct print_receiver {
    using value_type = out_t;

    void emplace(value_type&& r) noexcept {
        if (r.has_value()) {
            std::printf("when_any winner value=%d\n", r.value());
        } else {
            std::printf("when_any error\n");
        }
    }
};

int main() {
    auto leaf1 = make_blueprint<int>()
        | transform([](int x) noexcept { return x + 100; })
        | end();

    auto leaf2 = make_blueprint<int>()
        | transform([](int x) noexcept { return x + 200; })
        | end();

    auto p1 = make_lite_ptr<decltype(leaf1)>(std::move(leaf1));
    auto p2 = make_lite_ptr<decltype(leaf2)>(std::move(leaf2));

    auto bp = await_when_any(
        [](size_t i, int x) noexcept {
            (void)i; // winner index
            return out_t(value_tag, x);
        },
        [](flow_async_agg_err_t e) noexcept {
            return out_t(error_tag, std::move(e));
        },
        p1,
        p2)
        | end();

    auto bp_ptr = make_lite_ptr<decltype(bp)>(std::move(bp));
    auto runner = make_runner(bp_ptr, print_receiver{});
    runner(1, 2); // winner value is usually 101 or 202
}
```

## 🏗 Architecture sketch

High-resolution export (architecture + sequence in one SVG): [`architecture_overview.svg`](architecture_overview.svg)

```mermaid
%%{init: {
  'theme': 'base',
  'themeVariables': {
    'fontSize': '16px',
    'lineColor': '#475569',
    'primaryTextColor': '#0f172a',
    'clusterBorder': '#64748b',
    'clusterBkg': '#f8fafc'
  },
  'flowchart': {
    'nodeSpacing': 60,
    'rankSpacing': 70,
    'padding': 20
  }
}}%%
flowchart TB
  subgraph LAYERS[" "]
    direction LR

    subgraph DSL["DSL Layer (Public API)"]
      D0["make_blueprint()"]
      D1["operators:<br/>transform / then / on_error / catch_exception / via / await / await_when_all / await_when_any / end"]
      D2["output blueprint:<br/>flow_blueprint(I, O, Nodes...)"]
      D0 --> D1 --> D2
    end

    subgraph IMPL["Internal Implementation Layer"]
    direction LR

    subgraph ASYNC_MOD["Module 3: Async/Cancel Control"]
      A0["awaitable_factory / aggregator_awaitable_factory"]
      A1["awaitable_base / fast_awaitable_base<br/>external_async_awaitable (extension)<br/>access_delegate: submit_async / resume"]
      A2["flow_controller state machine<br/>(normal runner only)"]
      A3["when_all / when_any awaitables:<br/>launch sub-runners + merge/winner"]
      A0 --> A1
      A3 --> A0
      A2 -. cancel .-> A1
    end

    subgraph BP_MOD["Module 1: BP Builder"]
      B0["node wrappers:<br/>calc / via / async / end"]
      B1["build rules:<br/>calc+calc fusion -> zipped_callable (MAX_ZIP_N)<br/>via+via keeps newest via<br/>async+via forbidden, end is terminal"]
      B2["normalized storage:<br/>flat_storage + node tags<br/>end node fixed at index 0"]
      B0 --> B1 --> B2
    end

    subgraph RUN_MOD["Module 2: Runner Engine"]
      R0["flow_runner:<br/>normal path (cancel-aware)"]
      R1["flow_fast_runner:<br/>fast path (no flow_controller)"]
      R2["shared execution core:<br/>ipc(N-1) + node_tag dispatch"]
      R0 --> R2
      R1 --> R2
    end

    subgraph CORE_MOD["Module 4: Runtime Core"]
      C0["task_wrapper + callable_wrapper<br/>continuation transport (SBO/type-erasure)"]
      C1["result_t / lite_ptr / flat_storage<br/>typed payload and storage"]
      C2["pooling allocator + queue/static_stack primitives"]
      C0 --> C1 --> C2
    end
  end
  end

  subgraph EXT["External Integration"]
    X0["external executor:<br/>simple_executor / gsource_executor / uv_executor / custom"]
    X1["result sink:<br/>receiver.emplace(result_t(T, E))"]
    X2["optional fork template:<br/>flow/flow_fork_receiver_tmp.h<br/>fork_receiver&lt;Derived, FromBP, To...&gt; + forward(copy result_t)"]
  end

  D2 -->|"operator| normalization -> runnable graph"| B2
  B2 -->|"node tags + storage"| R0
  B2 -->|"node tags + storage"| R1
  R0 -->|"ipc start"| R2
  R1 -->|"ipc start"| R2
  R2 -->|"await/aggregate factory call"| A0
  A1 -->|"resume(result_t) -> continue ipc"| R2
  R0 -->|"register/drop cancel handler"| A2
  R2 -->|"continuation/payload/core primitives"| C0
  R2 -->|"via/non-inline continuation submit"| X0
  X0 -->|"execute task and re-enter runner"| R2
  R2 -->|"final result delivery"| X1
  X1 -. "optional fan-out" .-> X2
  X2 -->|"start downstream runner(s) + optional join bp"| R2

  classDef big font-size:16px,stroke-width:1.8px,padding:12px;
  class D0,D1,D2,B0,B1,B2,R0,R1,R2,A0,A1,A2,A3,C0,C1,C2,X0,X1,X2 big;

  style LAYERS fill:transparent,stroke:transparent,stroke-width:0px
  style DSL fill:#eef6ff,stroke:#2563eb,stroke-width:3px
  style IMPL fill:#f8fafc,stroke:#334155,stroke-width:3px
  style EXT fill:#ecfeff,stroke:#0891b2,stroke-width:3px
  style BP_MOD fill:#ffffff,stroke:#64748b,stroke-width:2px
  style RUN_MOD fill:#ffffff,stroke:#64748b,stroke-width:2px
  style ASYNC_MOD fill:#ffffff,stroke:#64748b,stroke-width:2px
  style CORE_MOD fill:#ffffff,stroke:#64748b,stroke-width:2px
```

```mermaid
sequenceDiagram
  participant U as User Code
  participant D as DSL/BP Builder
  participant R as flow_runner / flow_fast_runner
  participant A as Factory+Awaitable
  participant X as External Executor
  participant C as flow_controller
  participant S as Receiver

  U->>D: build pipeline by operator chain
  D-->>U: runnable blueprint (end at index 0)
  U->>R: make_runner(bp, receiver)<br/>or make_fast_runner(...)
  U->>R: operator()(input...)
  R->>R: ipc(N-1) + node_tag dispatch

  alt calc segment
    R->>R: inline eval, then ipc(I-1)
  else via / non-inline continuation
    R->>X: dispatch(task_wrapper)
    X-->>R: run continuation
  else await / when_all / when_any
    R->>A: factory(input result_t)
    A-->>R: access_delegate
    opt normal runner
      R->>C: lock_and_set_cancel_handler(...)
    end
    R->>A: submit_async()
    A-->>R: resume(result_t) exactly once
    R->>R: ipc<I-1> continue
  end

  R->>S: emplace(result_t(T, E))

  opt fork/fan-out receiver path
    S->>R: receiver.forward(copy result_t) starts downstream runner(s)
    R->>R: run sub-bp and optional join bp
    R->>S: deliver downstream result
  end

  opt external cancel (normal runner path)
    U->>C: cancel(soft/hard)
    C->>A: cancel handler
    A-->>R: resume(cancel_error)
  end
```

## 🔧 Key contracts

### `simple_executor`

Use one consumer thread and keep calls to `run()` non-reentrant. Producers
may dispatch before the consumer starts. `try_shutdown()` closes admission and
returns `true` even if shutdown was already requested. It can be called before
`run()`. The consumer drains all admitted tasks before returning. Dispatching
after shutdown aborts the process.

### Flow runner

- **Lifetime.** A view borrows its blueprint. Keep the blueprint and anything its callbacks reference alive through the last continuation.
- **Reuse.** A synchronous run can reuse the same runner after the call returns. After an asynchronous handoff, create a fresh runner for the next operation. A rejected submission delivered entirely inline leaves the runner reusable.
- **Inline completion.** To opt in, an awaitable declares `static constexpr bool completes_inline = true` and calls `resume()` before every successful `submit()` returns. A normal runner also requires controller cancellation to be disabled for that awaitable (for an `awaitable_base` type, set `support_cancel = false`). With an inline dispatcher the runner remains reusable if the rest of the flow stays inline.
- **Diagnostics.** Both runner types assert on reentry and reuse after handoff in debug builds. `is_consumed()` is a debug-only query. Defining `NDEBUG` removes that query, the state field, and its checks. Use the same setting across translation units that share runner types.

### Library-synthesized errors

With exceptions enabled, the default error channel carries FF's cancellation,
submission and aggregation errors as `std::exception_ptr` to a `flow_error`.
The exception derives from `std::logic_error` and preserves its historical
`what()` text. Use `code()` to classify the error, `index()` for the failing
aggregate branch, and `submit_code()` for the original nonzero submit status.
The latter two accessors return zero when their detail is absent. With the
default error channel, the awaitable factory and `then` capture exceptions as
`std::exception_ptr`, preserving the original exception type. Callbacks passed
directly to an awaitable delegate must return normally during `resume()`.

A rejected submission can carry request state through an optional awaitable
member `E make_submit_error(int submit_code) noexcept`. The runner invokes it
while the awaitable is alive and delivers the error after releasing the awaitable.
Use the hook when the awaitable and node output have the same error type.
The fallback tries `async_submission_failed_error<E>::make(int)` followed by the
legacy `make()` overload. Each factory receives the backend's signed status
when its signature accepts it.

For a no-exception pipeline, define the business data as `request_payload` and
use FF's single-pointer error handle. The request stores its payload first and
keeps a private submit code after it.

```cpp
using context = ff::request_context<request_payload>;
using error = context::error_type;
using result = ff::result_t<context*, error>;

// Member of the awaitable. context_ points to the current request.
error make_submit_error(int submit_code) noexcept {
    return context_->fail(submit_code);
}
```

Success steps access their data through `context::payload()`. In `on_error`,
a nonempty error gives access to `submit_code()` and `context()` for recovery.
Keep the request at a stable address through queued delivery and recovery. Each
handle reads the request's current slot, so reuse the slot after earlier
recovery has finished. A default-constructed handle is empty. Applications
can provide an empty error from custom factories for paths where no request is
available and check the handle before recovering.

In exception builds the hook can return a `std::exception_ptr` to a user
exception containing the same handle. A matching `catch_exception<T>` receives
the exception by const reference. An empty or non-matching `std::exception_ptr`
passes through as an error without invoking the handler. Const-callable
recovery handlers work in a borrowed `constexpr` blueprint.

### Fork pattern (template reference)

- `flux_foundry` does not enforce a single fork topology API because downstream start/join strategy is user-defined.
- If you need fork-style fan-out, use the template helper in `flow/flow_fork_receiver_tmp.h` and implement `forward(result_t<T, E>&&) noexcept` in your derived receiver.
- Base template shape: `fork_receiver<Derived, FromBP, To...>`; `Derived::forward(...)` is where you copy/route payload and start downstream runners.
- A complete fork+join reference implementation is in `test/flow_fork_join_semantics_test.cpp` (normal runner, fast runner, and cancel/error branches).

### Fast async lane

- `fast_awaitable_base`:
  - designed for throughput-first async path
  - no awaitable internal state-machine CAS on `submit/resume`
  - contract-based: if `submit()==0`, backend must guarantee `resume()` is called exactly once; if `submit()!=0`, backend must not call `resume()` afterward
- `await_when_all_fast(...)` / `await_when_any_fast(...)`:
  - use fast aggregator awaitables (`flow_when_all_fast_awaitable`, `flow_when_any_fast_awaitable`)
  - run subgraphs with `fast_runner`
  - fast path does not register `flow_controller` cancel handlers
  - intended as async fan-in convenience; for a purely synchronous fan-in hot path, direct composition is usually cheaper

Use a fast runner with a fast awaitable when the backend guarantees exactly
one terminal completion. To cancel in-flight work through a controller, use a
normal runner with an `awaitable_base` implementation that supports cancellation.

## 📊 Benchmark snapshots

**Runner and executor hot paths.** Median time per operation in nanoseconds, before → after, with each benchmark pinned to one core.

| Workload | Ryzen 7 3700X · GCC 16.2 | Raspberry Pi 4 · GCC 14.2 |
| --- | ---: | ---: |
| Normal runner, 20 synchronous transforms | 14.99 → 13.79 | 175.32 → 122.77 |
| Fast runner, same chain | 11.65 → 11.01 | 35.20 → 36.01 |
| Executor drain, per task in a prefilled queue of 1,024 | 7.00 → 5.68 | 65.31 → 49.37 |

The runner comparison isolates the Release reuse checks. The drain comparison covers the full change from `322ed72` to `e70e30e`. [Method, raw samples, and reproduction steps](bench/optimization_pass/results/2026-11-20-runner-drain/README.md).

The [2026-11-13 Asio / FF comparison](bench/horizontal_compare/results/2026-11-13/README.md)
uses the same Asio backend for native callbacks, real `asio::awaitable` /
`co_spawn` coroutines, and FF flows. Every request performs the same arithmetic
and logical asynchronous steps, with the same outstanding-request limit.

Selected **saturated throughput**, in million completed requests/s, using
native blocking waits (median of six independent processes per case):

| Host | Async work steps | Asio coroutine | FF fast awaitable + fast runner | FF throughput advantage |
|---|---:|---:|---:|---:|
| Ryzen 3700X / Linux | 1 | 1.259 | 1.992 | +58.2% |
| Ryzen 3700X / Linux | 4 | 0.540 | 0.653 | +21.0% |
| M1 Max / macOS | 1 | 1.708 | 2.227 | +30.4% |
| M1 Max / macOS | 4 | 0.701 | 0.784 | +11.9% |

Each chain has an initial consumer envelope before its work steps. Work=128
unsigned arithmetic iterations per step; capacity=1,024. FF creates a fresh
runner per request over a borrowed immutable blueprint. This measures
successful in-memory execution; cancellation/error behavior and network I/O
are outside the comparison. Native callbacks remain faster in these four
cases. Throughput gains do not imply the same latency gains: on Mac, single-step
blocking p99 at a fixed 500k requests/s is about 45 us for both FF fast and Asio
coroutines, and polling can worsen p99.9 while increasing CPU use.

The full report retains all **1,056 process trials**, variability, ordinary
FF runner/awaitable paths, polling results, and a separate Asio/UV cross-thread
handoff comparison. Reproduce it with:

```sh
python3 bench/horizontal_compare/battle.py
```

This comparison requires Python 3, git, a C++20 compiler, libuv and pkg-config;
it fetches pinned Asio 1.39.0 into a new output directory. **FF remains a C++14
library**; C++20 is used here to include Asio coroutines. See the
[methodology and runner options](bench/horizontal_compare/README.md).

For the general macOS/Linux suite, run `python3 bench/run.py`. The
[benchmark index](bench/README.md) also contains inline-flow snapshots, I/O
adapter probes, historical serial Asio results, and
[native / typed CUDA measurements on RTX 2080 Ti](bench/cuda/README.md).

## 🧪 Stress validation snapshot

Command:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DFLUX_FOUNDRY_BUILD_TESTS=ON
cmake --build build --config Release --target flux_foundry_flow_state_stress
ctest --test-dir build -C Release -R flow_state_stress --output-on-failure
```

Result summary (local run):

- ✅ `[PASS] state-machine stress passed`
- `async cancel race`: 5000/5000 completed, `timeout=0`, `duplicate_callback=0`
- `submit fail path`: 5000/5000 completed, all classified as submit-fail as expected
- `when_all` matrix: `normal/cancel`, `normal/no_cancel`, `fast/cancel`, `fast/no_cancel`
- `when_any` matrix: `normal/cancel`, `normal/no_cancel`, `fast/cancel`, `fast/no_cancel`

## 🔬 Formal model checking (TLA+)

In addition to stress/TSAN validation, the repository includes small **TLA+** models for key concurrency protocols in `test/model/`:

- `flow_controller` cancel-state protocol
- `simple_executor` ticket accounting / shutdown-drain
- `awaitable_base` / `fast_awaitable_base` callback lifecycle
- `flow_runner` async-node handshake path
- `flow_async_aggregator` (`when_all` / `when_any`, normal + fast)

These are **abstract protocol models** (not line-by-line C++ proofs) and are intended to complement runtime stress tests and sanitizers.

Run with TLC (example, from repo root):

```bash
java -cp /path/to/tla2tools.jar tlc2.TLC -config test/model/FlowControllerCancel.cfg test/model/FlowControllerCancel.tla
java -cp /path/to/tla2tools.jar tlc2.TLC -config test/model/SimpleExecutorTickets.cfg test/model/SimpleExecutorTickets.tla
```

See `test/model/README.md` for the full model list, assumptions, and additional TLC commands.

## 📁 Repository layout

```text
base/
CMakeLists.txt
executor/
extension/
flow/
memory/
task/
utility/
test/
test/CMakeLists.txt
build/test/    # generated probe executables in a normal out-of-tree build
README.md
```

## 📦 Requirements

- C++14 compiler (Clang/GCC/MSVC)
- CMake 3.16+ for the header-only library; CMake 3.18+ when building probes/tests
- Optional `gsource_executor`: Linux, `pkg-config`, and GLib 2 development files

## 📌 Notes

- Core library remains header-only.
- Probe/stress/perf sources live in `test/` (`*.cpp`).
- CUDA runtime/image backends are shipped as demo targets (`ctest -L demo`).
- Generated binaries stay in the selected CMake build tree.

## 📜 License

MIT

Debug `position` and `vaccine` checkpoints are available; their contracts and planned backend lifetime instrumentation are described in [the checkpoint design](docs/contract_vaccine_todo.md).

### Typed external operations with Portal

The [FF typed-call demo](docs/typed_async_demo.md) composes `await Host A`,
`await Host B`, and a business calculation in one reusable Blueprint. Portal
is an optional tool for schema-generated calls and owning invocations; FF owns
composition and scheduling. Both concrete callable and erased modes are shown,
including strict/relaxed no-exception builds.

A CUDA version runs scalar and image operations through one context. Its host
adapter is ordinary C++, while NVCC compiles only the device translation unit.
The example covers failed event recording and closing/releasing a context from a
continuation. See the walkthrough for build commands and actual GPU validation.
FF keeps its external-async/CUDA compatibility interfaces and has no mandatory
Portal dependency.

### Constant-initialized blueprint, runtime execution

Blueprints describe work; constant construction does not run that work. With C++20,
use `constinit auto` when a reusable blueprint should be initialized at compile time
but remain mutable for the existing runner/callable contracts:

```cpp
struct add_three {
    int operator()(int input) const noexcept { return input + 3; }
};
constexpr auto build_bp() {
    return flux_foundry::make_blueprint<int>()
        | flux_foundry::transform(add_three{})
        | flux_foundry::end();
}
constinit auto bp = build_bp(); // C++20; bp is NOT const
// At runtime: make_fast_runner_view(bp, receiver), then runner(request).
```

`test/constexpr_blueprint_demo.cpp` demonstrates repeated execution with runtime
inputs. CMake tests C++14 runtime construction, C++17 constexpr composition and
C++20 constinit initialization, with exceptions enabled and disabled when supported.
C++14 support is retained; internal lambda closure types prevent full constexpr
construction in C++14. C++17 supports constexpr construction when stored values
are constant-expression-compatible. `constexpr` is not `consteval`: runtime
construction and captures are still permitted.

Both `make_runner_view(bp, receiver)` and `make_fast_runner_view(bp, receiver)`
can borrow a `constexpr` blueprint with compatible nodes. The normal runner
retains its cancellation controller. Keep the blueprint and any references it
captures alive through the last continuation. A `static constexpr` blueprint
can serve runs that outlive the creating function.

For `transform`, the wrapper's const overload is enabled only
when the underlying const callable is nonthrowing and returns the same type as
the existing transform contract. Mutable-only callables retain their non-const
path and are deliberately rejected through a const BP. This does not promise
that all node kinds already support const execution, nor that a const callable
cannot mutate external shared data. Awaitable factories describe runtime work;
constant construction does not execute asynchronous I/O.

`test/const_transform_contract.cpp` checks const execution, mutable-callable
compatibility, stored state across fused nodes, and void conversions. CMake runs
it in the smoke/contract suite for C++14/17/20 with exceptions enabled and disabled.
