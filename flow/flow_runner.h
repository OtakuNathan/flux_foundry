#ifndef FLUX_FOUNDRY_FLOW_RUNNER_H
#define FLUX_FOUNDRY_FLOW_RUNNER_H

#include <atomic>
#include <cassert>
#include <type_traits>
#include <utility>

#include "../memory/padded_t.h"
#include "../memory/lite_ptr.h"
#include "../task/task_wrapper.h"
#include "../utility/callable_wrapper.h"
#include "../utility/back_off.h"

#include "flow_def.h"
#include "flow_awaitable.h"
#include "flow_blueprint.h"
#include "flow_receiver.h"

namespace flux_foundry {
    namespace flow_impl {
        template <typename T, typename = void>
        struct awaitable_supports_cancel : std::true_type {};

        template <typename T>
        struct awaitable_supports_cancel<T, void_t<decltype(
            std::integral_constant<bool, static_cast<bool>(T::support_cancel)>{})>>
            : std::integral_constant<bool, static_cast<bool>(T::support_cancel)> {};

        template <typename T>
        constexpr bool awaitable_supports_cancel_v = awaitable_supports_cancel<T>::value;

        template <typename Dispatcher, typename = void>
        struct is_inline_dispatcher
            : std::is_same<std::decay_t<Dispatcher>, inline_executor*> {};

        template <typename Dispatcher>
        struct is_inline_dispatcher<Dispatcher, void_t<typename std::decay_t<Dispatcher>::executor_t>>
            : std::is_same<typename std::decay_t<Dispatcher>::executor_t, inline_executor*> {};

        template <typename Dispatcher>
        constexpr bool is_inline_dispatcher_v = is_inline_dispatcher<Dispatcher>::value;
    }

    namespace runner_impl {
#ifndef NDEBUG
        enum class runner_state : unsigned char {
            ready,
            running,
            consumed,
        };

        struct invocation_guard {
            runner_state& state;

            explicit invocation_guard(runner_state& state_) noexcept : state(state_) {
                assert(state == runner_state::ready && "runner is already running or was consumed by asynchronous handoff");
                state = runner_state::running;
            }

            ~invocation_guard() noexcept {
                if (state == runner_state::running) {
                    state = runner_state::ready;
                }
            }
        };
#endif

        template <typename Node>
        using async_result_t = typename Node::Df_t::awaitable_t::async_result_type;

        template <typename Node>
        using can_forward_async_error = std::is_constructible<typename Node::O_t, in_place_index<1>,
            typename async_result_t<Node>::error_type&&>;

        template <typename Node>
        using async_failure_t = std::conditional_t<can_forward_async_error<Node>::value,
            typename Node::O_t::error_type, typename async_result_t<Node>::error_type>;

        template <typename E>
        auto submit_error_from_factory(int code, int) -> decltype(async_submission_failed_error<E>::make(code)) {
            return async_submission_failed_error<E>::make(code);
        }

        template <typename E>
        E submit_error_from_factory(int, long) {
            return async_submission_failed_error<E>::make();
        }

        template <typename E, typename Delegate>
        auto make_submit_error(Delegate& awaitable, int code, int)
            -> std::enable_if_t<std::is_same<decltype(awaitable.make_submit_error(code)), E>::value, E> {
            static_assert(noexcept(awaitable.make_submit_error(code)), "make_submit_error(int) must be noexcept.");
            return awaitable.make_submit_error(code);
        }

        template <typename E, typename Delegate>
        E make_submit_error(Delegate&, int code, long) {
            return submit_error_from_factory<E>(code, 0);
        }

        // Calculation and end nodes invoke their stored callable directly on the borrowed BP.
        template <typename Node, typename = void>
        struct const_handler_compatible : std::true_type {};

        template <typename Node>
        struct const_handler_compatible<Node, void_t<typename Node::F_t>>
            : std::integral_constant<bool, flow_impl::is_invocable_with<
                  const typename Node::F_t, typename Node::I_t&&>::value> {};

        template <typename Pointer>
        struct view_handlers_compatible : std::true_type {};

        template <typename I, typename O, typename... Nodes>
        struct view_handlers_compatible<const flow_impl::flow_blueprint<I, O, Nodes...>*>
            : conjunction<const_handler_compatible<Nodes>...> {};

        template <typename Pointer>
        constexpr bool check_view_handlers() {
            static_assert(view_handlers_compatible<Pointer>::value,
                "A const blueprint (including a constexpr variable) is borrowed as const, but a node "
                "cannot be called through const. Remove mutable from a handler that needs no mutable "
                "state, or provide a compatible const overload. For then/on_error, the const overload must "
                "return the same result type as the non-const call and be noexcept in strict no-exception "
                "mode. For stateful handlers, build a non-const "
                "blueprint using auto (or C++20 constinit auto for static storage).");
            return true;
        }

        template <typename BP>
        struct blueprint_storage_types {
            using bp_t = std::decay_t<BP>;
            using I_t = typename bp_t::I_t;
            using O_t = typename bp_t::O_t;
            using storage_t = typename bp_t::storage_t;
            static constexpr std::size_t node_count = bp_t::node_count;
            static_assert(flow_impl::is_blueprint_v<bp_t>, "bp_t must be a flow_blueprint");
            static_assert(node_count > 0, "attempting to run an empty blueprint");
        };

        template <typename Source>
        struct bp_storage;

        template <typename BP>
        struct bp_storage<BP*> : blueprint_storage_types<BP> {
            BP* p;
            explicit bp_storage(BP* bp) noexcept : p(bp) {}
            BP* operator->() const noexcept { return p; }
            explicit operator bool() const noexcept { return p != nullptr; }
        };

        template <typename BP>
        struct bp_storage<BP&> : blueprint_storage_types<BP> {
            BP& p;
            explicit bp_storage(BP& bp) noexcept : p(bp) {}
            BP* operator->() const noexcept { return &p; }
            explicit operator bool() const noexcept { return true; }
        };

        template <typename BP>
        struct bp_storage<lite_ptr<BP>> : blueprint_storage_types<BP> {
            lite_ptr<BP> p;
            explicit bp_storage(lite_ptr<BP> bp) noexcept : p(std::move(bp)) {}
            BP* operator->() const noexcept { return p.get(); }
            explicit operator bool() const noexcept { return static_cast<bool>(p); }
        };

        template <typename BP>
        struct bp_storage<BP&&> : bp_storage<lite_ptr<BP>> {
            explicit bp_storage(BP&& bp)
                : bp_storage<lite_ptr<BP>>(make_lite_ptr<BP>(std::move(bp))) {}
        };

        template <typename BP, std::enable_if_t<flow_impl::is_blueprint_v<BP>, int> = 0>
        bp_storage<BP&> borrow_blueprint(BP& bp) noexcept { return bp_storage<BP&>(bp); }

        template <typename BP, std::enable_if_t<flow_impl::is_blueprint_v<BP>, int> = 0>
        bp_storage<BP*> borrow_blueprint(BP* bp) noexcept { return bp_storage<BP*>(bp); }

        template <typename BP, std::enable_if_t<flow_impl::is_blueprint_v<BP>, int> = 0>
        void borrow_blueprint(BP&&) = delete;

        template <typename Source>
        using borrowed_storage_t = decltype(borrow_blueprint(std::declval<Source>()));
    }

    namespace fast_runner_impl = runner_impl;

    struct flow_controller;

    template <typename flow_bp, typename receiver_t, typename controller_ptr_t, typename blueprint_handle>
    struct flow_runner;

    enum runner_cancel {
        none,   // 0
        hard,   // 1
        soft,   // 2
        locked, // 3
        msk = locked,
        epoch = msk + 1,
    };

#if FLUX_FOUNDRY_FLOW_CONTROLLER_CACHE_ALIGN
    struct alignas(CACHE_LINE_SIZE) flow_controller {
#else
    struct flow_controller {
#endif
        template <typename flow_bp, typename receiver_t, typename controller_ptr_t, typename blueprint_handle>
        friend struct flow_runner;
    private:
        padded_t<std::atomic<size_t>, CACHE_LINE_SIZE> state_{ runner_cancel::none };
        detail::flow_async_cancel_handler_t cancel_handler{ cancel_stub };
        detail::flow_async_notify_handler_dropped_t notify_handler_dropped { drop_sub };
        detail::flow_async_cancel_param_t cancel_param { nullptr };

        // never ever call this
        auto lock_and_set_cancel_handler(detail::flow_async_cancel_handler_t new_cancel_handler,
            detail::flow_async_notify_handler_dropped_t new_notify_handler_dropped,
            detail::flow_async_cancel_param_t param) noexcept
        {
            auto& state = state_.get();

            auto exp = state.load(std::memory_order_acquire);
            if (exp & runner_cancel::msk) {
                return exp;
            }

            for (backoff_strategy<> backoff;; backoff.yield()) {
                if (state.compare_exchange_weak(exp, exp | runner_cancel::locked,
                        std::memory_order_acquire, std::memory_order_relaxed)) {
                    break;
                }

                if (exp & runner_cancel::msk) {
                    return exp;
                }
            }

            this->cancel_handler = new_cancel_handler;
            this->notify_handler_dropped = new_notify_handler_dropped;
            this->cancel_param = param;
            return exp | runner_cancel::locked;
        }

        // never ever call this
        void reset_cancel_handler_when_locked() noexcept {
            notify_handler_dropped(cancel_param);
            this->notify_handler_dropped = drop_sub;
            this->cancel_handler = cancel_stub;
            this->cancel_param = nullptr;
        }

        void unlock(size_t token) noexcept {
            auto& state = state_.get();
            state.compare_exchange_strong(token, token + 1,
                std::memory_order_release, std::memory_order_relaxed);
        }

        auto reset_cancel_handler() noexcept {
            auto& state = state_.get();

            auto exp = state.load(std::memory_order_acquire);
            if (exp & runner_cancel::msk) {
                return exp;
            }

            for (backoff_strategy<> backoff;; backoff.yield()) {
                if (state.compare_exchange_weak(exp, exp | runner_cancel::locked,
                    std::memory_order_acquire, std::memory_order_relaxed)) {
                    notify_handler_dropped(cancel_param);
                    this->notify_handler_dropped = drop_sub;
                    this->cancel_handler = cancel_stub;
                    this->cancel_param = nullptr;
                    state.store(exp + epoch, std::memory_order_release);
                    return exp;
                }

                if (exp & runner_cancel::msk) {
                    return exp;
                }
            }
        }

        static void cancel_stub(void*, cancel_kind) noexcept {};
        static void drop_sub(void*) noexcept {};

    public:
        // cancel() is thread-safe and may be called from external threads.
        // Internal handler/state transitions are coordinated with runner via lock bits + epoch.
        ~flow_controller() noexcept {
            reset_cancel_handler();
        }

        void cancel(bool force = false) noexcept {
            const auto kind = force ? runner_cancel::hard : runner_cancel::soft;
            auto& state = state_.get();

            auto exp = state.load(std::memory_order_acquire);
            if ((exp & runner_cancel::msk) == runner_cancel::soft 
                || (exp & runner_cancel::msk) == runner_cancel::hard) {
                return;
            }

            for (backoff_strategy<> backoff;; backoff.yield()) {
                exp &= ~size_t(runner_cancel::msk);
                auto target = exp | kind;
                if (state.compare_exchange_weak(exp, target, std::memory_order_acquire, std::memory_order_relaxed)) {
                    cancel_handler(cancel_param, force ? cancel_kind::hard : cancel_kind::soft);
                    notify_handler_dropped(cancel_param);
                    this->notify_handler_dropped = drop_sub;
                    this->cancel_handler = cancel_stub;
                    this->cancel_param = nullptr;
                    break;
                }

                if ((exp & runner_cancel::msk) == runner_cancel::soft 
                    || (exp & runner_cancel::msk) == runner_cancel::hard) {
                    return;
                }
            }
        }

        size_t cancel_state() const noexcept {
            auto& state = state_.get();
            return state.load(std::memory_order_acquire) & runner_cancel::msk;
        }

        bool is_force_canceled() const noexcept {
            return cancel_state() == runner_cancel::hard;
        }

        bool is_soft_canceled() const noexcept {
            return cancel_state() == runner_cancel::soft;
        }

        bool is_canceled() const noexcept {
            auto s = cancel_state();
            return s == runner_cancel::soft || s == runner_cancel::hard;
        }
    };

    // Concurrency contract:
    // - flow_runner object is NOT thread-safe.
    // - do not call operator() concurrently on the same runner instance.
    // - synchronous/inline execution may reuse the runner after operator() returns.
    // - after execution is handed off asynchronously, treat the original runner as consumed.
    // - async/via steps transfer execution by move-capturing runner state into continuations.
    // - flow_controller::cancel() may be invoked concurrently from other threads.
    template <typename flow_bp, typename receiver_type, typename controller_ptr_t = lite_ptr<flow_controller>,
              typename blueprint_handle = lite_ptr<std::decay_t<flow_bp>>>
    struct flow_runner {
        static constexpr std::size_t node_count = flow_bp::node_count;
        static_assert(node_count > 0, "attempting to run an empty blueprint");

        using bp_t = std::decay_t<flow_bp>;
        using receiver_t = std::decay_t<receiver_type>;

        static_assert(flow_impl::is_blueprint_v<bp_t>, "bp_t must be a flow_blueprint");
        static_assert(check_receiver_v<receiver_t>,
            "a valid receiver should:\n"
            "1. be nothrow move constructible.\n"
            "2. be nothrow copy constructible.\n"
            "in order to fully enable non-alloc in pipeline running, please make your receiver shared handle");
        static_assert(is_receiver_compatible<typename bp_t::O_t, receiver_t>::value,
            "the provided receiver isn't compatible with the current bp's output, A valid receiver should: "
            "1. has member:: typename value_type, which should be a result_t<T, E>, represents the result it receives\n"
            "2. has member function, whose signature is [ void emplace(result_t<T, E>&&) noexcept ]\n");

        using I_t = typename bp_t::I_t;
        using O_t = typename bp_t::O_t;
        using storage_t = typename bp_t::storage_t;

        using first_node_t = flat_storage_element_t<0, storage_t>;
        static_assert(std::is_same<typename first_node_t::tag, flow_impl::node_tag_end>::value,
            "A valid blueprint must end with an end");

        using bp_ptr = blueprint_handle;
        static_assert(runner_impl::check_view_handlers<decltype(std::declval<bp_ptr&>().operator->())>(),
            "invalid blueprint view");
        using controller_ptr = std::decay_t<controller_ptr_t>;

    private:
        compressed_pair<bp_ptr, receiver_t> data;
        controller_ptr controller;
#ifndef NDEBUG
        runner_impl::runner_state state_ = runner_impl::runner_state::ready;
#endif

        bp_ptr& bp() noexcept {
            return data.first();
        }

        receiver_t& receiver() noexcept {
            return data.second();
        }

    public:
        flow_runner() = delete;

        template <typename R = receiver_t, std::enable_if_t<is_stub_receiver_v<R>>* = nullptr>
        explicit flow_runner(bp_ptr bp_, controller_ptr controller_, receiver_t receiver_ = receiver_t()) noexcept
            : data(std::move(bp_), std::move(receiver_)), controller(std::move(controller_)) {
        }

        template <typename R = receiver_t, std::enable_if_t<!is_stub_receiver_v<R>>* = nullptr>
        explicit flow_runner(bp_ptr bp_, controller_ptr controller_, receiver_t receiver_) 
            noexcept(std::is_nothrow_move_constructible<receiver_t>::value)
            : data(std::move(bp_), std::move(receiver_)), controller(std::move(controller_)) {
        }
        
        // only call this after you start a runner(calling operator())
        // this will return the controller for the THIS run.
        controller_ptr get_controller() const noexcept {
            return controller;
        }

#ifndef NDEBUG
        bool is_consumed() const noexcept {
            return state_ == runner_impl::runner_state::consumed;
        }
#endif

        // A false return means the run did not start; no receiver will be invoked.
        bool operator()(const I_t& param)
            noexcept(std::is_nothrow_copy_constructible<I_t>::value && noexcept(init_controller())) {
            if (!bp() || (!controller && !init_controller())) return false;
#ifndef NDEBUG
            runner_impl::invocation_guard guard{state_};
#endif
            ipc<node_count - 1>::run(*this, I_t(param));
            return true;
        }

        bool operator()(I_t&& param) noexcept(noexcept(init_controller())) {
            if (!bp() || (!controller && !init_controller())) return false;
#ifndef NDEBUG
            runner_impl::invocation_guard guard{state_};
#endif
            ipc<node_count - 1>::run(*this, std::move(param));
            return true;
        }

        template <typename ... Args,
            std::enable_if_t<std::is_constructible<I_t, in_place_index<0>, Args&& ...>::value>* = nullptr>
        bool operator()(Args&& ... params)
            noexcept(std::is_nothrow_constructible<I_t, in_place_index<0>, Args&&...>::value && noexcept(init_controller())) {
            if (!bp() || (!controller && !init_controller())) return false;
#ifndef NDEBUG
            runner_impl::invocation_guard guard{state_};
#endif
            I_t input(value_tag, std::forward<Args>(params)...);
            ipc<node_count - 1>::run(*this, std::move(input));
            return true;
        }

    private:
        // Default controllers are created lazily; custom controllers must be supplied.
        template <typename P = controller_ptr, std::enable_if_t<std::is_same<P, lite_ptr<flow_controller>>::value, int> = 0>
        bool init_controller() noexcept(!FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS) {
#if FLUX_FOUNDRY_FLOW_CONTROLLER_ALIGNED_ALLOC
            controller = make_lite_ptr_with_allocator<flow_controller>(aligned_malloc_allocator{});
#else
            controller = make_lite_ptr<flow_controller>();
#endif
            return static_cast<bool>(controller);
        }

        template <typename P = controller_ptr, std::enable_if_t<!std::is_same<P, lite_ptr<flow_controller>>::value, int> = 0>
        bool init_controller() noexcept {
            return false;
        }

        template <typename D, size_t AlignN, typename A>
        static flow_controller* controller_raw_ptr(const lite_ptr<flow_controller, D, AlignN, A>& c) noexcept {
            return c.get();
        }

        static flow_controller* controller_raw_ptr(flow_controller* c) noexcept {
            return c;
        }

        template <std::size_t I>
        struct ipc {
            template <typename param_t, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void run(flow_runner& self, param_t&& in) noexcept {
                using node_t = flat_storage_element_t<I, storage_t>;
                using node_i_t = typename node_t::I_t;
                using error_type = typename node_i_t::error_type;

                const auto cs = self.controller->cancel_state();
                UNLIKELY_IF (cs == runner_cancel::hard) {
                    using end_node_t = flat_storage_element_t<0, storage_t>;
                    using end_in_t = typename end_node_t::I_t;
                    using end_err_t = typename end_in_t::error_type;
                    ipc<0>::run(self, end_in_t(error_tag, cancel_error<end_err_t>::make(cancel_kind::hard)));
                    return;
                }

                auto& node = get<I>(self.bp()->nodes_);
                UNLIKELY_IF (cs == runner_cancel::soft) {
                    dispatch(node, self, node_i_t(error_tag, cancel_error<error_type>::make(cancel_kind::soft)), typename node_t::tag{}, std::true_type{});
                    return;
                }

                dispatch(node, self, std::forward<param_t>(in), typename node_t::tag{}, std::false_type{});
            }

            template <typename param_t, size_t I_ = I, std::enable_if_t<I_ == 0>* = nullptr>
            static void run(flow_runner& self, param_t&& param) noexcept {
                self.receiver().emplace(get<0>(self.bp()->nodes_).f(std::forward<param_t>(param)));
            }

        private:
            template <typename node_t, typename param_t, typename canceled, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void dispatch(node_t& node, flow_runner& self, param_t&& in, flow_impl::node_tag_calc, canceled) noexcept {
                ipc<I - 1>::run(self, node.f(std::forward<param_t>(in)));
            }

            template <typename node_t, typename param_t, typename canceled>
            static void dispatch(node_t& node, flow_runner& self, param_t&& in,
                                 flow_impl::node_tag_observer, canceled) noexcept {
                node.f(static_cast<const std::decay_t<param_t>&>(in));
                ipc<I - 1>::run(self, std::forward<param_t>(in));
            }

            // dispatch impl
            template <typename dispatcher_t, typename param_t>
            static void dispatch_impl(dispatcher_t&, flow_runner& self, param_t&& in,
                                      std::true_type  /* inline executor? */) noexcept {
                ipc<I - 1>::run(self, std::forward<param_t>(in));
            }

            template <typename dispatcher_t, typename param_t>
            static void dispatch_impl(dispatcher_t& dispatcher, flow_runner& self, param_t&& in,
                                      std::false_type /* inline executor? */) noexcept {
#ifndef NDEBUG
                self.state_ = runner_impl::runner_state::consumed;
#endif
                dispatcher(
                    task_wrapper_sbo([data = self.data,
                                      controller = self.controller,
                                      in = std::forward<param_t>(in)]() mutable noexcept {
                        flow_runner next_runner(std::move(data.first()), std::move(controller), std::move(data.second()));
                        ipc<I - 1>::run(next_runner, std::move(in));
                    })
                );
            }

            template <typename node_t, typename param_t, typename canceled, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void dispatch(node_t& node, flow_runner& self, param_t&& in, flow_impl::node_tag_via, canceled) noexcept {
                dispatch_impl(node.dispatcher, self, std::forward<param_t>(in), 
                    std::integral_constant<bool, flow_impl::is_inline_dispatcher_v<typename node_t::D_t>>{}
                );
            }

            template <typename Node, typename E, typename Inline>
            static void dispatch_async_failure(Node& node, flow_runner& self, E&& error, Inline inlined,
                                               std::true_type) noexcept {
                dispatch_impl(node.dispatcher(), self, typename Node::O_t(error_tag, std::forward<E>(error)), inlined);
            }

            template <typename Node, typename E, typename Inline>
            static void dispatch_async_failure(Node& node, flow_runner& self, E&& error, Inline inlined,
                                               std::false_type) noexcept {
                using resume_t = runner_impl::async_result_t<Node>;
                make_async_next_step<resume_t>(self.data, node.dispatcher(), node.adaptor(), self.controller, inlined)(
                    resume_t(error_tag, std::forward<E>(error)));
            }

            template <typename node_t, typename param_t, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void dispatch(node_t& node, flow_runner& self, param_t&&, flow_impl::node_tag_async, std::true_type /*canceled?*/) noexcept {
                using error_t = runner_impl::async_failure_t<node_t>;
                dispatch_async_failure(node, self, cancel_error<error_t>::make(cancel_kind::soft),
                    std::integral_constant<bool, flow_impl::is_inline_dispatcher_v<typename node_t::D_t>>{},
                    runner_impl::can_forward_async_error<node_t>{});
            }

            // Keep the concrete closure until the delegate stores it, avoiding
            // an intermediate type-erased callback and its payload move. Compress
            // empty adaptors with the owned state: a lambda's ordinary empty
            // member can otherwise push a continuation past the SBO boundary.
            // Keep copying the active runner's state until submission returns.
            // no cancel
            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t, typename controller_t>
            static auto make_async_next_step(const bp_ptr& data, const dispatcher_t&,
                const adaptor_t& adaptor, controller_t&& controller, std::true_type) noexcept {
                return [continuation = make_compressed_pair(data, adaptor),
                        controller = std::forward<controller_t>(controller)](resume_param_t&& in) mutable noexcept {
                    auto& data = continuation.first();
                    auto& adaptor = continuation.second();
                    flow_runner next_runner(std::move(data.first()), std::move(controller), std::move(data.second()));
                    ipc<I - 1>::run(next_runner, adaptor(std::move(in)));
                };
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t, typename controller_t>
            static auto make_async_next_step(const bp_ptr& data, const dispatcher_t& dispatcher,
                const adaptor_t& adaptor, controller_t&& controller, std::false_type) noexcept {
                return [continuation = make_compressed_pair(data, adaptor), dispatcher = dispatcher,
                        controller = std::forward<controller_t>(controller)](resume_param_t&& in) mutable noexcept {
                    dispatcher(task_wrapper_sbo([continuation = std::move(continuation),
                                         controller = std::move(controller),
                                         in = std::move(in)]() mutable noexcept {
                            auto& data = continuation.first();
                            auto& adaptor = continuation.second();
                            flow_runner next_runner(std::move(data.first()), std::move(controller), std::move(data.second()));
                            ipc<I - 1>::run(next_runner, adaptor(std::move(in)));
                        })
                    );
                };
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t, typename controller_t,
                typename inline_executor_t>
            static auto make_submit_next_step(
                flow_runner&, const bp_ptr& data, const dispatcher_t& dispatcher, const adaptor_t& adaptor,
                controller_t&& controller, inline_executor_t inline_executor, std::false_type) noexcept {
                return make_async_next_step<resume_param_t>(data, dispatcher, adaptor,
                    std::forward<controller_t>(controller), inline_executor);
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t, typename controller_t>
            static auto make_submit_next_step(
                flow_runner& self, const bp_ptr&, const dispatcher_t&, const adaptor_t& adaptor,
                controller_t&&, std::true_type, std::true_type) noexcept {
                return [runner = &self, adaptor_ptr = &adaptor](resume_param_t&& in) noexcept {
                    ipc<I - 1>::run(*runner, (*adaptor_ptr)(std::move(in)));
                };
            }

            // with cancel
            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t, typename controller_t>
            static auto make_async_next_step(const bp_ptr& data, const dispatcher_t&,
                const adaptor_t& adaptor, controller_t&& controller, size_t token, std::true_type) noexcept {
                return [continuation = make_compressed_pair(data, adaptor), state = token,
                        controller = std::forward<controller_t>(controller)]
                        (resume_param_t&& in) mutable noexcept {
                    auto& data = continuation.first();
                    auto& adaptor = continuation.second();
                    auto& cs = controller->state_.get();
                    auto exp = state;
                        
                    // am I still have the lock?
                    LIKELY_IF (cs.load(std::memory_order_relaxed) != state
                               || !cs.compare_exchange_strong(exp, state + epoch,
                                                              std::memory_order_relaxed, std::memory_order_relaxed)) {
                        // no it is freed by guard.
                        controller->reset_cancel_handler();
                    } else {
                        // yes, I can reset cancel handler.
                        controller->reset_cancel_handler_when_locked();
                        cs.fetch_add(1, std::memory_order_release);
                    }

                    flow_runner next_runner(std::move(data.first()), std::move(controller), std::move(data.second()));
                    ipc<I - 1>::run(next_runner, adaptor(std::move(in)));
                };
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t, typename controller_t>
            static auto make_async_next_step(const bp_ptr& data, const dispatcher_t& dispatcher,
                const adaptor_t& adaptor, controller_t&& controller, size_t token, std::false_type) noexcept {
                return [continuation = make_compressed_pair(data, adaptor), state = token,
                        controller = std::forward<controller_t>(controller), dispatcher = dispatcher]
                        (resume_param_t&& in) mutable noexcept {
                    dispatcher(task_wrapper_sbo([continuation = std::move(continuation),
                                             controller = std::move(controller),
                                             state = state,
                                             in = std::move(in)]() mutable noexcept {
                            auto& data = continuation.first();
                            auto& adaptor = continuation.second();
                            auto& cs = controller->state_.get();
                            auto exp = state;
                            // am I still have the lock?
                            LIKELY_IF (cs.load(std::memory_order_relaxed) != state
                                       || !cs.compare_exchange_strong(exp, state + epoch,
                                                                      std::memory_order_relaxed, std::memory_order_relaxed)) {
                                // no it is freed by guard.
                                controller->reset_cancel_handler();
                            } else {
                                // yes, I can reset cancel handler.
                                controller->reset_cancel_handler_when_locked();
                                cs.fetch_add(1, std::memory_order_release);
                            }

                            flow_runner next_runner(std::move(data.first()), std::move(controller), std::move(data.second()));
                                ipc<I - 1>::run(next_runner, adaptor(std::move(in)));
                        })
                    );
                };
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t, typename controller_t,
                typename inline_executor_t>
            static auto make_submit_next_step(
                flow_runner&, const bp_ptr& data, const dispatcher_t& dispatcher, const adaptor_t& adaptor,
                controller_t&& controller, size_t token, inline_executor_t inline_executor, std::false_type) noexcept {
                return make_async_next_step<resume_param_t>(data, dispatcher, adaptor,
                    std::forward<controller_t>(controller), token, inline_executor);
            }

            template <typename node_t, typename param_t, size_t I_ = I>
            static void dispatch_async_node(node_t& node, flow_runner& self, param_t&& in, std::true_type /* no controller cancel */) noexcept {
                auto& dispatcher = node.dispatcher();
                auto& adaptor = node.adaptor();
                auto& factory = node.factory();

                auto awaitable_or_error = factory(std::forward<param_t>(in));
                using is_inline_executor_t = std::integral_constant<bool, flow_impl::is_inline_dispatcher_v<typename node_t::D_t>>;
                // failed to create the awaitable
                UNLIKELY_IF (!awaitable_or_error.has_value()) {
                    dispatch_async_failure(node, self, std::move(awaitable_or_error.error()), is_inline_executor_t{},
                        runner_impl::can_forward_async_error<node_t>{});
                    return;
                }
                
                auto &awaitable = awaitable_or_error.value();
                using resume_param_t = typename node_t::Df_t::awaitable_t::async_result_type;
                using awaitable_t = typename node_t::Df_t::awaitable_t;
                using completes_inline_t = conjunction<is_inline_executor_t, awaitable_completes_inline<awaitable_t>>;
                // The asynchronous continuation copies its controller when
                // captured; inline completion only borrows this runner.
                awaitable.emplace_nextstep(
                    make_submit_next_step<resume_param_t>(self, self.data, dispatcher, adaptor,
                        self.controller, is_inline_executor_t{}, completes_inline_t{})
                );

#ifndef NDEBUG
                if (!completes_inline_t::value) self.state_ = runner_impl::runner_state::consumed;
#endif
                const int submit_code = awaitable.submit_async();
                UNLIKELY_IF (submit_code != 0) {
#ifndef NDEBUG
                    if (is_inline_executor_t::value) self.state_ = runner_impl::runner_state::running;
#endif
                    auto failure = runner_impl::make_submit_error<runner_impl::async_failure_t<node_t>>(awaitable, submit_code, 0);
                    awaitable.release();
                    dispatch_async_failure(node, self, std::move(failure), is_inline_executor_t{},
                        runner_impl::can_forward_async_error<node_t>{});
                }
            }

            template <typename node_t, typename param_t, size_t I_ = I>
            static void dispatch_async_node(node_t& node, flow_runner& self, param_t&& in, std::false_type /* normal */) noexcept {
                auto& dispatcher = node.dispatcher();
                auto& adaptor = node.adaptor();
                auto& factory = node.factory();

                using is_inline_executor_t = std::integral_constant<bool, flow_impl::is_inline_dispatcher_v<typename node_t::D_t>>;
                auto awaitable_or_error = factory(std::forward<param_t>(in));

                // failed to create the awaitable
                UNLIKELY_IF (!awaitable_or_error.has_value()) {
                    dispatch_async_failure(node, self, std::move(awaitable_or_error.error()), is_inline_executor_t{},
                        runner_impl::can_forward_async_error<node_t>{});
                    return;
                }

                // awaitable is successfully created
                auto &awaitable = awaitable_or_error.value();
                detail::flow_async_cancel_handler_t cancel_handler = nullptr;
                detail::flow_async_cancel_param_t param = nullptr;
                detail::flow_async_notify_handler_dropped_t notify_dropped = nullptr;
                awaitable.provide_cancel_handler(&cancel_handler, &notify_dropped, &param);
                
                // first make a copy here
                auto controller = self.controller;

                auto state = self.controller->lock_and_set_cancel_handler(cancel_handler, notify_dropped, param);
                UNLIKELY_IF ((state & runner_cancel::msk) != runner_cancel::locked) {
                    notify_dropped(param);
                    auto cancel_type = self.controller->is_soft_canceled() ? cancel_kind::soft : cancel_kind::hard;
                    // operation is canceled
                    awaitable.release();
                    using error_t = runner_impl::async_failure_t<node_t>;
                    dispatch_async_failure(node, self, cancel_error<error_t>::make(cancel_type), is_inline_executor_t{},
                        runner_impl::can_forward_async_error<node_t>{});
                    return;
                }

                // ok prepare to submit asio
                struct guard {
                    flow_controller* controller;
                    size_t token;
                    ~guard() noexcept {
                        if (controller) controller->unlock(token);
                    }
                };

                guard g{ controller_raw_ptr(controller), state };
                using resume_param_t = typename node_t::Df_t::awaitable_t::async_result_type;
                using completes_inline_t = std::false_type;
                awaitable.emplace_nextstep(make_submit_next_step<resume_param_t>(self, self.data, dispatcher, adaptor,
                    std::move(controller), state, is_inline_executor_t{}, completes_inline_t{})
                );

#ifndef NDEBUG
                if (!completes_inline_t::value) self.state_ = runner_impl::runner_state::consumed;
#endif
                const int submit_code = awaitable.submit_async();
                UNLIKELY_IF (submit_code != 0) {
#ifndef NDEBUG
                    if (is_inline_executor_t::value) self.state_ = runner_impl::runner_state::running;
#endif
                    self.controller->reset_cancel_handler_when_locked();
                    g.controller->unlock(state);
                    g.controller = nullptr;

                    auto failure = runner_impl::make_submit_error<runner_impl::async_failure_t<node_t>>(awaitable, submit_code, 0);
                    awaitable.release();
                    dispatch_async_failure(node, self, std::move(failure), is_inline_executor_t{},
                        runner_impl::can_forward_async_error<node_t>{});
                }
            }

            template <typename node_t, typename param_t, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void dispatch(node_t& node, flow_runner& self, param_t&& in, flow_impl::node_tag_async, std::false_type /*canceled?*/) noexcept {
                using awaitable_t = typename node_t::Df_t::awaitable_t;
                using no_cancel_t = disjunction<
                    is_fast_awaitable<awaitable_t>,
                    negation<flow_impl::awaitable_supports_cancel<awaitable_t>>>;
                dispatch_async_node(node, self, std::forward<param_t>(in), no_cancel_t{});
            }
        };
    };

    template <typename bp_t>
    auto make_runner(lite_ptr<bp_t> bp) {
        static_assert(flow_impl::is_blueprint_v<bp_t>, "bp_t must be a flow_blueprint");
        return flow_runner<bp_t, stub_receiver<typename bp_t::O_t>>(std::move(bp), make_lite_ptr<flow_controller>());
    }

    template <typename bp_t, typename receiver_t>
    auto make_runner(lite_ptr<bp_t> bp, receiver_t receiver) {
        return flow_runner<bp_t, receiver_t>(std::move(bp), lite_ptr<flow_controller>(), std::move(receiver));
    }

    // The caller keeps the borrowed blueprint alive through every continuation.
    template <typename Source, typename Storage = runner_impl::borrowed_storage_t<Source>>
    auto make_runner_view(Source&& source) {
        using receiver = stub_receiver<typename Storage::O_t>;
        using runner = flow_runner<typename Storage::bp_t, receiver, lite_ptr<flow_controller>, Storage>;
        return runner(runner_impl::borrow_blueprint(std::forward<Source>(source)), make_lite_ptr<flow_controller>());
    }

    template <typename Source, typename Receiver,
              typename Storage = runner_impl::borrowed_storage_t<Source>>
    auto make_runner_view(Source&& source, Receiver receiver) {
        using runner = flow_runner<typename Storage::bp_t, Receiver, lite_ptr<flow_controller>, Storage>;
        return runner(runner_impl::borrow_blueprint(std::forward<Source>(source)), {}, std::move(receiver));
    }

    template <typename flow_bp_storage, typename receiver_type>
    struct flow_fast_runner {
        static constexpr std::size_t node_count = flow_bp_storage::node_count;
        static_assert(node_count > 0, "attempting to run a empty blueprint");

        using bp_t = typename flow_bp_storage::bp_t;
        using receiver_t = std::decay_t<receiver_type>;

        using bp_pointer = decltype(std::declval<flow_bp_storage&>().operator->());
        static_assert(runner_impl::check_view_handlers<bp_pointer>(), "invalid blueprint view");

        static_assert(flow_impl::is_blueprint_v<bp_t>, "bp_t must be a flow_blueprint");
        static_assert(check_receiver_v<receiver_t>,
            "a valid receiver should:\n"
            "1. be nothrow move constructible.\n"
            "2. be nothrow copy constructible.\n"
            "in order to fully enable non-alloc in pipeline running, please make your receiver shared handle");
        static_assert(is_receiver_compatible<typename bp_t::O_t, receiver_t>::value,
            "the provided receiver isn't compatible with the current bp's output, A valid receiver should: "
            "1. has member:: typename value_type, which should be a result_t<T, E>, represents the result it receives\n"
            "2. has member function, whose signature is [ void emplace(result_t<T, E>&&) noexcept ]\n");

        using I_t = typename bp_t::I_t;

        using first_node_t = flat_storage_element_t<0, typename bp_t::storage_t>;
        static_assert(std::is_same<typename first_node_t::tag, flow_impl::node_tag_end>::value,
            "A valid blueprint must end with an end");

        using storage_t = typename bp_t::storage_t;
    private:
        compressed_pair<flow_bp_storage, receiver_t> data;
#ifndef NDEBUG
        runner_impl::runner_state state_ = runner_impl::runner_state::ready;
#endif

        flow_bp_storage& bp() noexcept {
            return data.first();
        }

        receiver_t& receiver() noexcept {
            return data.second();
        }

    public:
        flow_fast_runner() = delete;

        template <typename R = receiver_t, std::enable_if_t<is_stub_receiver_v<R>>* = nullptr>
        explicit flow_fast_runner(flow_bp_storage&& bp_, receiver_t receiver_ = receiver_t())
            : data(std::move(bp_), std::move(receiver_)) {
        }

        template <typename R = receiver_t, std::enable_if_t<!is_stub_receiver_v<R>>* = nullptr>
        explicit flow_fast_runner(flow_bp_storage&& bp_, receiver_t receiver_)
            : data(std::move(bp_), std::move(receiver_)) {
        }

#ifndef NDEBUG
        bool is_consumed() const noexcept {
            return state_ == runner_impl::runner_state::consumed;
        }
#endif

        bool operator()(const I_t& param)
            noexcept(std::is_nothrow_copy_constructible<I_t>::value) {
            if (!bp()) {
                return false;
            }
#ifndef NDEBUG
            runner_impl::invocation_guard guard{state_};
#endif

            ipc<node_count - 1>::run(*this, I_t(param));
            return true;
        }

        bool operator()(I_t&& param) noexcept {
            if (!bp()) {
                return false;
            }
#ifndef NDEBUG
            runner_impl::invocation_guard guard{state_};
#endif
            ipc<node_count - 1>::run(*this, std::move(param));
            return true;
        }

        template <typename ... Args,
            std::enable_if_t<std::is_constructible<I_t, in_place_index<0>, Args&& ...>::value>* = nullptr>
        bool operator()(Args&& ... params)
            noexcept(std::is_nothrow_constructible<I_t, in_place_index<0>, Args&&...>::value) {
            if (!bp()) {
                return false;
            }
#ifndef NDEBUG
            runner_impl::invocation_guard guard{state_};
#endif
            ipc<node_count - 1>::run(*this, I_t(value_tag, std::forward<Args>(params)...));
            return true;
        }

    private:
        template <std::size_t I>
        struct ipc {
            template <typename param_t, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void run(flow_fast_runner& self, param_t&& in) noexcept {
                using node_t = flat_storage_element_t<I, storage_t>;
                dispatch(get<I>(self.bp()->nodes_), self, std::forward<param_t>(in), typename node_t::tag {});
            }

            template <typename param_t, size_t I_ = I, std::enable_if_t<I_ == 0>* = nullptr>
            static void run(flow_fast_runner& self, param_t&& param) noexcept {
                self.receiver().emplace(get<0>(self.bp()->nodes_).f(std::forward<param_t>(param)));
            }
        private:
            template <typename node_t, typename param_t, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void dispatch(node_t& node, flow_fast_runner& self, param_t&& in, flow_impl::node_tag_calc) noexcept {
                ipc<I - 1>::run(self, node.f(std::forward<param_t>(in)));
            }

            template <typename node_t, typename param_t>
            static void dispatch(node_t& node, flow_fast_runner& self, param_t&& in,
                                 flow_impl::node_tag_observer) noexcept {
                node.f(static_cast<const std::decay_t<param_t>&>(in));
                ipc<I - 1>::run(self, std::forward<param_t>(in));
            }

            // dispatch impl
            template <typename dispatcher_t, typename param_t>
            static void dispatch_impl(dispatcher_t&, flow_fast_runner& self, param_t&& in, std::true_type) noexcept {
                ipc<I - 1>::run(self, std::forward<param_t>(in));
            }

            template <typename dispatcher_t, typename param_t>
            static void dispatch_impl(dispatcher_t& dispatcher, flow_fast_runner& self, param_t&& in, std::false_type) noexcept {
#ifndef NDEBUG
                self.state_ = runner_impl::runner_state::consumed;
#endif
                dispatcher(
                    task_wrapper_sbo([data = self.data,
                                      in = std::forward<param_t>(in)]() mutable noexcept {
                        flow_fast_runner next_runner(std::move(data.first()), std::move(data.second()));
                        ipc<I - 1>::run(next_runner, std::move(in));
                    })
                );
            }

            // via
            template <typename node_t, typename param_t, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void dispatch(node_t& node, flow_fast_runner& self, param_t&& in, flow_impl::node_tag_via) noexcept {
                dispatch_impl(node.dispatcher, self, std::forward<param_t>(in), 
                    std::integral_constant<bool, flow_impl::is_inline_dispatcher_v<typename node_t::D_t>>{});
            }

            // Keep the concrete closure until the delegate stores it, avoiding
            // an intermediate type-erased callback and its payload move. Compress
            // empty adaptors with the owned state: a lambda's ordinary empty
            // member can otherwise push a continuation past the SBO boundary.
            // Keep copying the active runner's state until submission returns.
            // no cancel
            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t>
            static auto make_async_next_step(const bp_ptr& data, const dispatcher_t&,
                const adaptor_t& adaptor, std::true_type) noexcept {
                return [continuation = make_compressed_pair(data, adaptor)](resume_param_t&& in) mutable noexcept {
                    auto& data = continuation.first();
                    auto& adaptor = continuation.second();
                    flow_fast_runner next_runner(std::move(data.first()), std::move(data.second()));
                    ipc<I - 1>::run(next_runner, adaptor(std::move(in)));
                };
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t>
            static auto make_async_next_step(const bp_ptr& data, const dispatcher_t& dispatcher,
                const adaptor_t& adaptor, std::false_type) noexcept {
                return [continuation = make_compressed_pair(data, adaptor), dispatcher = dispatcher](resume_param_t&& in) mutable noexcept {
                    dispatcher(task_wrapper_sbo([continuation = std::move(continuation),
                                         in = std::move(in)]() mutable noexcept {
                            auto& data = continuation.first();
                            auto& adaptor = continuation.second();
                            flow_fast_runner next_runner(std::move(data.first()), std::move(data.second()));
                            ipc<I - 1>::run(next_runner, adaptor(std::move(in)));
                        })
                    );
                };
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t,
                typename inline_executor_t>
            static auto make_submit_next_step(
                flow_fast_runner&, const bp_ptr& data, const dispatcher_t& dispatcher, const adaptor_t& adaptor,
                inline_executor_t inline_executor, std::false_type) noexcept {
                return make_async_next_step<resume_param_t>(data, dispatcher, adaptor, inline_executor);
            }

            template <typename resume_param_t, typename bp_ptr, typename dispatcher_t, typename adaptor_t>
            static auto make_submit_next_step(
                flow_fast_runner& self, const bp_ptr&, const dispatcher_t&, const adaptor_t& adaptor,
                std::true_type, std::true_type) noexcept {
                return [runner = &self, adaptor_ptr = &adaptor](resume_param_t&& in) noexcept {
                    ipc<I - 1>::run(*runner, (*adaptor_ptr)(std::move(in)));
                };
            }

            template <typename Node, typename E, typename Inline>
            static void dispatch_async_failure(Node& node, flow_fast_runner& self, E&& error, Inline inlined,
                                               std::true_type) noexcept {
                dispatch_impl(node.dispatcher(), self, typename Node::O_t(error_tag, std::forward<E>(error)), inlined);
            }

            template <typename Node, typename E, typename Inline>
            static void dispatch_async_failure(Node& node, flow_fast_runner& self, E&& error, Inline inlined,
                                               std::false_type) noexcept {
                using resume_t = runner_impl::async_result_t<Node>;
                make_async_next_step<resume_t>(self.data, node.dispatcher(), node.adaptor(), inlined)(
                    resume_t(error_tag, std::forward<E>(error)));
            }

            template <typename node_t, typename param_t, size_t I_ = I, std::enable_if_t<I_ != 0>* = nullptr>
            static void dispatch(node_t& node, flow_fast_runner& self, param_t&& in, flow_impl::node_tag_async) noexcept {
                auto& dispatcher = node.dispatcher();
                auto& adaptor = node.adaptor();
                auto& factory = node.factory();

                auto awaitable_or_err = factory(std::forward<param_t>(in));
                using is_inline_executor_t = std::integral_constant<bool, flow_impl::is_inline_dispatcher_v<typename node_t::D_t>>;

                UNLIKELY_IF (!awaitable_or_err.has_value()) {
                    // failed to create the awaitable
                    dispatch_async_failure(node, self, std::move(awaitable_or_err.error()), is_inline_executor_t{},
                        runner_impl::can_forward_async_error<node_t>{});
                    return;
                }

                auto &awaitable = awaitable_or_err.value();
                using resume_param_t = typename node_t::Df_t::awaitable_t::async_result_type;
                using awaitable_t = typename node_t::Df_t::awaitable_t;
                using completes_inline_t = conjunction<is_inline_executor_t, awaitable_completes_inline<awaitable_t>>;
                awaitable.emplace_nextstep(
                    make_submit_next_step<resume_param_t>(self, self.data, dispatcher, adaptor,
                        is_inline_executor_t{}, completes_inline_t{})
                );

#ifndef NDEBUG
                if (!completes_inline_t::value) self.state_ = runner_impl::runner_state::consumed;
#endif
                const int submit_code = awaitable.submit_async();
                UNLIKELY_IF (submit_code != 0) {
#ifndef NDEBUG
                    if (is_inline_executor_t::value) self.state_ = runner_impl::runner_state::running;
#endif
                    auto failure = runner_impl::make_submit_error<runner_impl::async_failure_t<node_t>>(awaitable, submit_code, 0);
                    awaitable.release();
                    dispatch_async_failure(node, self, std::move(failure), is_inline_executor_t{},
                        runner_impl::can_forward_async_error<node_t>{});
                }
            }

        };
    };

    template <typename bp_t,
        std::enable_if_t<conjunction_v<
            flow_impl::is_blueprint<std::decay_t<bp_t>>,
            negation<std::is_lvalue_reference<bp_t>>
        >, int> = 0>
    auto make_fast_runner(bp_t&& bp) {
        using bp_decay = std::decay_t<bp_t>;
        using bp_storage = runner_impl::bp_storage<bp_decay&&>;
        return flow_fast_runner<bp_storage, stub_receiver<typename bp_decay::O_t>>(bp_storage(std::move(bp)));
    }

    template <typename bp_t,
        std::enable_if_t<flow_impl::is_blueprint_v<std::decay_t<bp_t>>, int> = 0>
    auto make_fast_runner(bp_t&) = delete;

    template <typename bp_t>
    auto make_fast_runner(lite_ptr<bp_t> bp) noexcept {
        static_assert(flow_impl::is_blueprint_v<bp_t>, "bp_t must be a flow_blueprint");
        using bp_storage = runner_impl::bp_storage<lite_ptr<bp_t>>;
        return flow_fast_runner<bp_storage, stub_receiver<typename bp_t::O_t>>(bp_storage(std::move(bp)));
    }

    template <typename bp_t, typename receiver_t,
        std::enable_if_t<conjunction_v<
            flow_impl::is_blueprint<std::decay_t<bp_t>>,
            negation<std::is_lvalue_reference<bp_t>>
        >, int> = 0>
    auto make_fast_runner(bp_t&& bp, receiver_t receiver) {
        using bp_decay = std::decay_t<bp_t>;
        using bp_storage = runner_impl::bp_storage<bp_decay&&>;
        return flow_fast_runner<bp_storage, receiver_t>(bp_storage(std::move(bp)), std::move(receiver));
    }

    template <typename bp_t, typename receiver_t,
        std::enable_if_t<flow_impl::is_blueprint_v<std::decay_t<bp_t>>, int> = 0>
    auto make_fast_runner(bp_t&, receiver_t) = delete;

    template <typename bp_t, typename receiver_t>
    auto make_fast_runner(lite_ptr<bp_t> bp, receiver_t receiver) noexcept {
        using bp_storage = runner_impl::bp_storage<lite_ptr<bp_t>>;
        return flow_fast_runner<bp_storage, receiver_t>(bp_storage(std::move(bp)), std::move(receiver));
    }

    template <typename BP, typename Receiver = stub_receiver<typename BP::O_t>>
    auto make_fast_runner_view(BP* bp, Receiver receiver = Receiver{}) noexcept {
        using storage = runner_impl::bp_storage<BP*>;
        return flow_fast_runner<storage, Receiver>(runner_impl::borrow_blueprint(bp), std::move(receiver));
    }

    template <typename BP, typename Receiver = stub_receiver<typename BP::O_t>,
              std::enable_if_t<flow_impl::is_blueprint_v<BP>, int> = 0>
    auto make_fast_runner_view(BP& bp, Receiver receiver = Receiver{}) noexcept {
        using storage = runner_impl::bp_storage<BP&>;
        return flow_fast_runner<storage, Receiver>(runner_impl::borrow_blueprint(bp), std::move(receiver));
    }

    template <typename BP, typename Receiver = stub_receiver<typename BP::O_t>>
    void make_fast_runner_view(const BP&&, Receiver = Receiver{}) = delete;
} // namespace flux_foundry

#endif // FLUX_FOUNDRY_FLOW_RUNNER_H
