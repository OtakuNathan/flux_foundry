#ifndef FLUX_FOUNDRY_DYNAMIC_GROUP_H
#define FLUX_FOUNDRY_DYNAMIC_GROUP_H

#include "flow_async_aggregator.h"
#include "dynamic_group_graph.h"
#include "../memory/inplace_t.h"
#include "../memory/aligned_alloc.h"
#include <limits>
#include <vector>

namespace flux_foundry {

    // The job count is input data. A reusable parent node holds no per-run state.
    template <class BP>
    struct dynamic_batch {
        using input_type = typename BP::I_t::value_type;
        lite_ptr<BP> blueprint;
        std::vector<input_type> inputs;
        size_t width = (std::numeric_limits<size_t>::max)();
    };

    namespace detail {
        enum class group_policy { all, any, settled };
        template <class BP, group_policy Policy, bool Fast = false>
        class dynamic_group;

        // Never expose unfinished slots to the winner's consumer.
        template <class BP, group_policy Policy, bool Fast>
        class group_result {
            using group = dynamic_group<BP, Policy, Fast>;
            intrusive_awaitable_ptr<group> pin;
            friend group;

            explicit group_result(group* g) noexcept : pin(g) {}

        public:
            size_t size() const noexcept {
                return pin->count;
            }

            typename BP::O_t& operator[](size_t index) noexcept {
                assert(index < size());
                return pin->at(index).result.get();
            }
        };

        template <class BP, bool Fast>
        class group_result<BP, group_policy::any, Fast> {
            using group = dynamic_group<BP, group_policy::any, Fast>;
            intrusive_awaitable_ptr<group> pin;
            friend group;

            explicit group_result(group* g) noexcept : pin(g) {}

        public:
            size_t winner() const noexcept {
                return pin->decision.load(std::memory_order_acquire);
            }

            typename BP::O_t& get() noexcept {
                return pin->at(winner()).result.get();
            }
        };

        template <class Group, class Result, bool Fast>
        using group_base =
            std::conditional_t<Fast, fast_awaitable_base<Group, Result, flow_async_agg_err_t>,
                               awaitable_base<Group, Result, flow_async_agg_err_t>>;

        template <class BP, group_policy Policy, bool Fast>
        class dynamic_group final : public group_base<dynamic_group<BP, Policy, Fast>,
                                                      group_result<BP, Policy, Fast>, Fast> {
            using error = flow_async_agg_err_t;
            using input = result_t<dynamic_batch<BP>, error>;
            using output = typename BP::O_t;
            using result_view = group_result<BP, Policy, Fast>;
            using graph = dynamic_group_graph;
            using phase = graph::phase;
            using event = graph::event;
            friend class group_result<BP, Policy, Fast>;
            static_assert(std::is_same<typename output::error_type, error>::value,
                          "Child errors must use the FF aggregation channel");
            static_assert(std::is_nothrow_move_constructible<output>::value,
                          "Publishing a child receipt must not throw");
            static_assert(std::is_nothrow_move_constructible<typename BP::I_t::value_type>::value,
                          "Launching a child must not throw");

            struct fast_slot {
                inplace_t<output> result;
            };

            struct normal_slot {
                flow_controller controller;
                inplace_t<output> result;
            };

            using slot = std::conditional_t<Fast, fast_slot, normal_slot>;
            using fast_tag = std::integral_constant<bool, Fast>;

            input request;
            const size_t count;
            unsigned char* storage = nullptr;

            static bool valid_batch(const dynamic_batch<BP>& job) noexcept {
                return job.blueprint && job.width;
            }

            slot& at(size_t i) noexcept {
                return *reinterpret_cast<slot*>(storage + i * sizeof(slot));
            }

            // One writer per slot. The acquire of completed joins all earlier RMWs;
            // decision independently publishes the winning slot for early success.
            std::atomic<size_t> decision, completed{0}, signals{0};
            std::atomic<bool> cancelled{false};
            size_t launched = 0;
            phase state = graph::initial;

            struct receiver {
                using value_type = output;
                intrusive_awaitable_ptr<dynamic_group> owner;
                size_t index;

                void emplace(output&& r) noexcept {
                    owner->publish(index, std::move(r));
                }
            };

            void publish(size_t i, output r) noexcept {
                bool decisive = Policy == group_policy::any
                                    ? r.has_value()
                                    : Policy == group_policy::all && r.has_error();
                at(i).result.emplace(std::move(r));
                if (decisive) {
                    auto expected = count;
                    decision.compare_exchange_strong(expected, i, std::memory_order_release,
                                                     std::memory_order_relaxed);
                }
                completed.fetch_add(1, std::memory_order_acq_rel);
                signal();
            }

            void step(event e) noexcept {
                state = graph::next(state, e);
                assert(state != phase::Invalid);
            }

            auto make_child(receiver r, std::false_type) noexcept {
                return flow_runner<BP, receiver, flow_controller*>(
                    request.value().blueprint, &at(r.index).controller, std::move(r));
            }

            auto make_child(receiver r, std::true_type) noexcept {
                // Every continuation holds the receiver pin, which owns the batch blueprint.
                return make_fast_runner_view(*request.value().blueprint, std::move(r));
            }

            void launch(size_t i) noexcept {
                auto child = make_child(receiver{intrusive_awaitable_ptr<dynamic_group>(this), i},
                                        fast_tag{});
                if (!child(std::move(request.value().inputs[i]))) {
                    publish(
                        i, output(error_tag, runner_impl::submit_error_from_factory<error>(-1, 0)));
                }
            }

            // Fast children finish independently and keep their own group pins.
            void cancel_children(std::true_type) noexcept {}

            void cancel_children(std::false_type) noexcept {
                for (size_t i = 0; i < launched; ++i) {
                    at(i).controller.cancel(true);
                }
            }

            // Only the zero-to-one notifier drives admission. Inline child completion,
            // cancellation and foreign threads just deposit work while it runs.
            // Closing permanently retains the gate; late receipts only release pins.
            void signal() noexcept {
                if (signals.fetch_add(1, std::memory_order_acq_rel) != 0) {
                    return;
                }
                size_t observed = 1;
                for (;;) {
                    if (!Fast && cancelled.load(std::memory_order_acquire)) {
                        step(event::Cancel);
                        cancel_children(fast_tag{});
                        return; // awaitable_base owns the parent's cancellation delivery
                    }
                    const size_t done = completed.load(std::memory_order_acquire);
                    const size_t chosen = decision.load(std::memory_order_acquire);
                    if (state == phase::Running && chosen != count) {
                        if (Policy == group_policy::any) {
                            step(event::Win);
                            cancel_children(fast_tag{});
                            return this->resume(async_result_type(value_tag, result_view(this)));
                        }
                        step(event::Fail);
                        cancel_children(fast_tag{});
                        continue;
                    }
                    if (state == phase::Stopping) {
                        if (done == launched) {
                            step(event::Drain);
                            return this->resume(async_result_type(
                                error_tag, async_any_failed_error<error>::make(chosen)));
                        }
                    } else if (done == count) {
                        step(event::Finish);
                        if (Policy == group_policy::any) {
                            return this->resume(async_result_type(
                                error_tag, async_all_failed_error<error>::make()));
                        }
                        return this->resume(async_result_type(value_tag, result_view(this)));
                    } else if (launched < count && launched - done < request.value().width) {
                        step(event::Launch);
                        launch(launched++);
                        continue;
                    }
                    const auto previous = signals.fetch_sub(observed, std::memory_order_acq_rel);
                    if (previous == observed) {
                        return;
                    }
                    observed = previous - observed;
                }
            }

        public:
            using async_result_type = result_t<result_view, error>;

            explicit dynamic_group(input&& in) noexcept
                : request(std::move(in)),
                  // Invalid batches fail in submit() without allocating any slots.
                  count(request.has_value() && valid_batch(request.value())
                            ? request.value().inputs.size()
                            : 0),
                  decision(count) {
                if (!count || count > (std::numeric_limits<size_t>::max)() / sizeof(slot)) {
                    return;
                }
                storage = static_cast<unsigned char*>(
                    flux_foundry::aligned_alloc(alignof(slot), count * sizeof(slot)));
                if (storage) {
                    for (size_t i = 0; i < count; ++i) {
                        ::new (storage + i * sizeof(slot)) slot{};
                    }
                }
            }

            ~dynamic_group() noexcept {
                if (storage) {
                    for (size_t i = 0; i < count; ++i) {
                        at(i).~slot();
                    }
                    aligned_free(storage);
                }
            }

            bool available() const noexcept {
                return !count || storage;
            }

            int submit() noexcept {
                if (request.has_error()) {
                    this->resume(async_result_type(error_tag, std::move(request).error()));
                    return 0;
                }
                if (!valid_batch(request.value())) {
                    return -1;
                }
                signal();
                return 0;
            }

            template <bool F = Fast, std::enable_if_t<!F && !Fast, int> = 0>
            void cancel() noexcept {
                cancelled.store(true, std::memory_order_release);
                signal();
            }
        };
    } // namespace detail

    template <class BP>
    using dynamic_when_all = detail::dynamic_group<BP, detail::group_policy::all>;
    template <class BP>
    using dynamic_when_any = detail::dynamic_group<BP, detail::group_policy::any>;
    template <class BP>
    using dynamic_when_all_settled = detail::dynamic_group<BP, detail::group_policy::settled>;

    template <class BP>
    using dynamic_when_all_fast = detail::dynamic_group<BP, detail::group_policy::all, true>;
    template <class BP>
    using dynamic_when_any_fast = detail::dynamic_group<BP, detail::group_policy::any, true>;
    template <class BP>
    using dynamic_when_all_settled_fast =
        detail::dynamic_group<BP, detail::group_policy::settled, true>;
} // namespace flux_foundry
#endif
