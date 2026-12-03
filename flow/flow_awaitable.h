
//
// Created by Nathan on 1/27/2026.
//

#ifndef FLUX_FOUNDRY_FLOW_AWAITABLE_H
#define FLUX_FOUNDRY_FLOW_AWAITABLE_H

#include "../base/traits.h"
#include <atomic>
#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
#include <exception>
#endif
#include <new>
#include <type_traits>
#include "../memory/pooling.h"
#if FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL
#include "../memory/identity_pool.h"
#endif
#include "../memory/result_t.h"
#include "../utility/callable_wrapper.h"
#include "flow_def.h"

namespace flux_foundry {
    static_assert(FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL == 0 || FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL == 1,
        "FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL must be 0 or 1");
    namespace detail {
#if FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL
        template <typename T>
        using awaitable_pool = identity_pooling_base<T, FLUX_FOUNDRY_AWAITABLE_POOL_SLOT_COUNT>;
#else
        template <typename T>
        using awaitable_pool = pooling_base<T, FLUX_FOUNDRY_AWAITABLE_POOL_SLOT_COUNT>;
#endif
        template <typename E, typename Awaitable>
        E make_awaitable_submit_error(Awaitable& op, int code) noexcept {
            static_assert(std::is_same<decltype(op.make_submit_error(code)), E>::value,
                "make_submit_error(int) must return the awaitable's error type.");
            static_assert(noexcept(op.make_submit_error(code)), "make_submit_error(int) must be noexcept.");
            return op.make_submit_error(code);
        }

        // An opt-in request adapter does not consume or replace an upstream error.
        template <typename A, typename = void>
        struct forwards_awaitable_input_error : std::false_type {};

        template <typename A>
        struct forwards_awaitable_input_error<A, void_t<typename A::forward_input_error>>
            : std::true_type {};
    }
    // Opt-in contract for awaitables which always call resume() from submit()
    // before returning success. The default is deliberately conservative: an
    // awaitable is assumed to hand work off asynchronously unless it declares
    // `static constexpr bool completes_inline = true`. An awaitable_base-derived
    // type must additionally opt out of controller cancellation with
    // `static constexpr bool support_cancel = false`; otherwise cancel() may
    // resume the continuation from another thread during submit().
    template <typename T, typename = void>
    struct awaitable_completes_inline : std::false_type {};

    template <typename T>
    struct awaitable_completes_inline<T, void_t<decltype(
        std::integral_constant<bool, static_cast<bool>(T::completes_inline)>{})>>
        : std::integral_constant<bool, static_cast<bool>(T::completes_inline)> {};

    template <typename T>
    constexpr bool awaitable_completes_inline_v = awaitable_completes_inline<T>::value;

    // Contract: Awaitables in flux_foundry MUST NOT start any side effects before submit_async() is called.
    template <typename derived, typename T, typename E>
    struct awaitable_base : public detail::awaitable_pool<derived> {
    private:
        // State transitions:
        // idle -> waiting (via submit_async, atomic CAS)
        // waiting -> done (via resume, atomic CAS)
        // Only one thread can successfully transition from idle->waiting
        // Only one thread (either async completion or cancel) can transition waiting->done.
        enum wait_state {
            idle, // No operation in progress
            waiting, // Waiting for async operation
            done, // Operation done, callback not run yet
        };

        using next_step_t = callable_wrapper<void(result_t<T, E>&&)>;
        std::atomic<wait_state> status;
        std::atomic<size_t> refcount;
        next_step_t next_step;

        static void notify_cancel_handler_dropped(void* self_) noexcept {
            auto self = static_cast<awaitable_base*>(self_);
            self->release();
        }

        void do_resume(result_t<T, E>&& result) noexcept {
            this->next_step(std::move(result));
            release();
        }

        static void cancel(void* self_, cancel_kind kind) noexcept {
            auto self = static_cast<awaitable_base*>(self_);
            auto expected = waiting;
            if (!self->status.compare_exchange_strong(expected, done,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }

            static_cast<derived*>(self)->cancel();
            result_t<T, E> cancel_result(error_tag, flux_foundry::cancel_error<E>::make(kind));
            self->do_resume(std::move(cancel_result));
        }
    public:
        struct access_delegate {
            awaitable_base* self;

            void emplace_nextstep(next_step_t&& next) noexcept {
                self->next_step = std::move(next);
            }

            // Fresh continuations can be constructed directly in their final storage.
            template <typename F, std::enable_if_t<conjunction_v<
                negation<is_self_constructing<next_step_t, std::decay_t<F>>>,
                callable_handle_impl::is_callable_and_compatible<std::decay_t<F>, void, result_t<T, E>&&>,
                std::is_constructible<next_step_t, F&&>>, int> = 0>
            void emplace_nextstep(F&& next)
                noexcept(noexcept(std::declval<next_step_t&>() = std::declval<F&&>())) {
                if (self->next_step) {
                    // Preserve replacement guarantees if next aliases the old callback.
                    self->next_step = std::forward<F>(next);
                } else {
                    self->next_step.template emplace<F>(std::forward<F>(next));
                }
            }

            int submit_async() noexcept {
                // can only submit once
                auto expected = idle;
                if (!self->status.compare_exchange_strong(expected, waiting,
                    std::memory_order_release, std::memory_order_relaxed)) {
                    return -1;
                }

                // Keep awaitable alive across derived::submit(); submit() may
                // synchronously complete and drop refs via resume/cancel paths.
                self->retain();
                auto code = static_cast<derived*>(self)->submit();
                if (code != 0) {
                    self->status.store(idle, std::memory_order_release);
                    self->release();
                    return code;
                }

                self->release();
                return 0;
            }

            void provide_cancel_handler(detail::flow_async_cancel_handler_t* cancel_handler,
                detail::flow_async_notify_handler_dropped_t* drop, 
                detail::flow_async_cancel_param_t* param) noexcept {
                *cancel_handler = cancel;
                *drop = notify_cancel_handler_dropped;
                *param = self;
                self->retain();
            }

            // Called only after a rejected submit while the runner still owns the awaitable.
            template <typename A = derived, typename = decltype(std::declval<A&>().make_submit_error(0))>
            E make_submit_error(int code) const noexcept {
                return detail::make_awaitable_submit_error<E>(*static_cast<derived*>(self), code);
            }

            void release() noexcept {
                self->release();
            }
        };

        // NEVER EVER CALL THIS BY HAND
        access_delegate delegate() noexcept {
            return access_delegate{ this };
        }

        // [Usage Contract]
        // Call this in your submit() implementation IF AND ONLY IF the async backend
        // holds a reference to this object (i.e., it will trigger a callback later).
        // This creates a "Backend Reference" preventing the object from being destroyed
        // prematurely by cancellation.
        void retain() noexcept {
            refcount.fetch_add(1, std::memory_order_relaxed);
        }

        // [Usage Contract]
        // Call this in your call back implementation right after the calling of resume()
        // IF AND ONLY IF the async backend holds a reference to this object (i.e., it will trigger a callback later).
        // This releases a "Backend Reference" preventing the object from being leaked
        void release() noexcept {
#if FLUX_FOUNDRY_WITH_TSAN
            UNLIKELY_IF(refcount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
#else
            UNLIKELY_IF(refcount.fetch_sub(1, std::memory_order_release) == 1) {
                std::atomic_thread_fence(std::memory_order_acquire);
#endif
#if FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL
                detail::awaitable_pool<derived>::destroy_pooled(static_cast<derived*>(this));
#else
                delete static_cast<derived*>(this);
#endif
            }
        }

        // THIS IS THE ONLY FUNCTION YOU COULD SAFELY CALL BY HAND,
        // awaitable implementation should call resume(result_t<T, E>) after it finished the async operation,
        // CRITICAL: CALLING RESUME MUST BE THE LAST THING YOU DO WITH (this) OF A AWAITABLE.
        void resume(result_t<T, E>&& io_result) noexcept {
            auto expected = waiting;
            if (!status.compare_exchange_strong(expected, done,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
            do_resume(std::move(io_result));
        }

        awaitable_base() noexcept
            : status{ idle }, refcount(1) {
        }
    };

    // Fast awaitable contract:
    // 1) If submit() returns 0, the external async mechanism must eventually invoke resume()
    //    exactly once.
    // 2) If submit() returns non-zero, it is a submit failure path; backend must NOT invoke
    //    resume() afterward.
    // 3) runner does not register flow_controller cancel handlers for fast awaitable.
    // 4) if the external async mechanism supports cancellation, cancel-completion must also
    //    invoke resume() exactly once (typically with an error/canceled result).
    // 5) success-completion and cancel-completion are mutually exclusive: only one path may win.
    //    After one path invokes resume(), the other path must not invoke resume() again.
    // 6) resume() must be the last operation touching this and must be called exactly once.
    // 7) `fast_awaitable_base` does not by itself publish `next_step` across threads.
    //    The backend, derived awaitable, or executor/dispatch mechanism must ensure
    //    that `next_step` is visible to the thread or execution context that calls
    //    `resume()`.
    template <typename derived, typename T, typename E>
    struct fast_awaitable_base : public detail::awaitable_pool<derived> {
    private:
        using next_step_t = callable_wrapper<void(result_t<T, E>&&)>;
        std::atomic<size_t> refcount;
        next_step_t next_step;

        void do_resume(result_t<T, E>&& result) noexcept {
            this->next_step(std::move(result));
            release();
        }

    public:
        struct access_delegate {
            fast_awaitable_base* self;

            void emplace_nextstep(next_step_t&& next) noexcept {
                self->next_step = std::move(next);
            }

            // Fresh continuations can be constructed directly in their final storage.
            template <typename F, std::enable_if_t<conjunction_v<
                negation<is_self_constructing<next_step_t, std::decay_t<F>>>,
                callable_handle_impl::is_callable_and_compatible<std::decay_t<F>, void, result_t<T, E>&&>,
                std::is_constructible<next_step_t, F&&>>, int> = 0>
            void emplace_nextstep(F&& next)
                noexcept(noexcept(std::declval<next_step_t&>() = std::declval<F&&>())) {
                if (self->next_step) {
                    // Preserve replacement guarantees if next aliases the old callback.
                    self->next_step = std::forward<F>(next);
                } else {
                    self->next_step.template emplace<F>(std::forward<F>(next));
                }
            }

            int submit_async() noexcept {
                // Keep one backend ref from successful submit() until resume().
                // submit()==0: external backend owns exactly one terminal resume().
                // submit()!=0: synchronous submit failure, no later resume() allowed.
                self->retain();
                auto code = static_cast<derived*>(self)->submit();
                self->release();
                return code;
            }

            // Called only after a rejected submit while the runner still owns the awaitable.
            template <typename A = derived, typename = decltype(std::declval<A&>().make_submit_error(0))>
            E make_submit_error(int code) const noexcept {
                return detail::make_awaitable_submit_error<E>(*static_cast<derived*>(self), code);
            }

            void release() noexcept {
                self->release();
            }
        };

        access_delegate delegate() noexcept {
            return access_delegate{ this };
        }

        void retain() noexcept {
            refcount.fetch_add(1, std::memory_order_relaxed);
        }

        void release() noexcept {
#if FLUX_FOUNDRY_WITH_TSAN
            UNLIKELY_IF(refcount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
#else
            UNLIKELY_IF(refcount.fetch_sub(1, std::memory_order_release) == 1) {
                std::atomic_thread_fence(std::memory_order_acquire);
#endif
#if FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL
                detail::awaitable_pool<derived>::destroy_pooled(static_cast<derived*>(this));
#else
                delete static_cast<derived*>(this);
#endif
            }
        }

        void resume(result_t<T, E>&& io_result) noexcept {
            // Contract-critical: call from exactly one terminal path.
            // Do not call from both success and cancel completion.
            do_resume(std::move(io_result));
        }

        fast_awaitable_base() noexcept
            : refcount(1) {
        }
    };

    template <typename T, typename = void>
    struct is_awaitable : std::false_type {};

    template <typename T>
    struct is_awaitable<T, void_t<typename T::async_result_type>>
        : conjunction<std::is_final<T>,
            std::is_base_of<awaitable_base<T,
                typename T::async_result_type::value_type,
                typename T::async_result_type::error_type>, T>> {};

    template <typename T>
    constexpr bool is_awaitable_v = is_awaitable<T>::value;

    template <typename T, typename = void>
    struct is_fast_awaitable : std::false_type {};

    template <typename T>
    struct is_fast_awaitable<T, void_t<typename T::async_result_type>>
            : conjunction<std::is_final<T>,
                        std::is_base_of<fast_awaitable_base<T,
                            typename T::async_result_type::value_type,
                            typename T::async_result_type::error_type>, T>> {};

    template <typename T>
    constexpr bool is_fast_awaitable_v = is_fast_awaitable<T>::value;

    template <typename awaitable>
    struct awaitable_factory {
        template <typename U>
        constexpr static auto detect_submit_async(int)
            -> conjunction<std::is_convertible<decltype(std::declval<U&>().submit()), int>,
            std::integral_constant<bool, noexcept(std::declval<U&>().submit())>>;

        template <typename U>
        constexpr static auto detect_submit_async(...) -> std::false_type;
        
        static_assert(decltype(detect_submit_async<awaitable>(0))::value,
            "awaitable requirement: Missing or invalid 'submit'.\n"
            "Expected signature: int submit() noexcept.");

        static_assert(is_awaitable_v<awaitable> || is_fast_awaitable_v<awaitable>,
            "Awaitable must be a valid awaitable (inherits awaitable_base) "
            "or fast_awaitable (inherits fast_awaitable_base).");

        template <typename U>
        constexpr static auto detect_cancel(int) ->
            std::integral_constant<bool, noexcept(std::declval<U&>().cancel())>;

        template <typename U>
        constexpr static auto detect_cancel(...) -> std::false_type;

        static_assert(!is_awaitable_v<awaitable> || decltype(detect_cancel<awaitable>(0))::value,
            "awaitable requirement: Missing 'void cancel() noexcept'.\n"
            "Only awaitable_base-derived types require this.");

        using node_error_t = typename awaitable::async_result_type::error_type;
        using awaitable_t = awaitable;

#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
        static constexpr bool captures_exception =
            std::is_constructible<node_error_t, std::exception_ptr>::value;
#else
        static constexpr bool captures_exception = false;
#endif
        static constexpr bool allow_throwing_ctor =
            FLUX_FOUNDRY_HAS_EXCEPTIONS && (captures_exception || !FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS);

        template <typename U>
        constexpr static auto detect_available(int)
            -> conjunction<std::is_convertible<decltype(std::declval<U&>().available()), int>,
            std::integral_constant<bool, noexcept(std::declval<U&>().available())>>;

        template <typename U>
        constexpr static auto detect_available(...) -> std::false_type;

        static_assert(captures_exception || decltype(detect_available<awaitable>(0))::value,
            "awaitable requirement: Missing 'bool available() noexcept'.\n"
            "Must be able to provide whether the awaitable is fully created and initialized.");

    private:
        template <typename A>
        static auto available(A* aw, int) noexcept -> std::enable_if_t<decltype(detect_available<A>(0))::value, bool> {
            return static_cast<bool>(aw->available());
        }

        static bool available(awaitable*, ...) noexcept { return true; }

#if FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS
        template <typename ... Args>
        static result_t<typename awaitable::access_delegate, node_error_t>
        create(std::true_type, Args&& ... param) noexcept {
            try {
                auto aw = new awaitable(std::forward<Args>(param)...);
                if (!allow_throwing_ctor && !available(aw, 0)) {
                    aw->release();
                    return result_t<typename awaitable::access_delegate, node_error_t>(
                        error_tag, awaitable_creating_error<std::exception_ptr>::make());
                }
                return result_t<typename awaitable::access_delegate, node_error_t>(value_tag, aw->delegate());
            } catch (...) {
                return result_t<typename awaitable::access_delegate, node_error_t>(error_tag, std::current_exception());
            }
        }
#endif

        template <typename ... Args>
        static result_t<typename awaitable::access_delegate, node_error_t>
        create(std::false_type, Args&& ... param) noexcept {
            auto aw = new (std::nothrow) awaitable(std::forward<Args>(param)...);
            UNLIKELY_IF (!aw) {
                return result_t<typename awaitable::access_delegate, node_error_t>(error_tag, awaitable_creating_error<node_error_t>::make());
            }

            UNLIKELY_IF(!aw->available()) {
                aw->release();
                return result_t<typename awaitable::access_delegate, node_error_t>(error_tag, awaitable_creating_error<node_error_t>::make());
            }

            return result_t<typename awaitable::access_delegate, node_error_t>(value_tag, aw->delegate());
        }

    public:
        using output_t = result_t<typename awaitable::access_delegate, node_error_t>;

        template <typename A = awaitable, typename T, typename E,
            std::enable_if_t<detail::forwards_awaitable_input_error<A>::value &&
                std::is_nothrow_constructible<node_error_t, E&&>::value &&
                std::conditional_t<allow_throwing_ctor, std::is_constructible<A, result_t<T, E>&&>,
                    std::is_nothrow_constructible<A, result_t<T, E>&&>>::value, int> = 0>
        output_t operator()(result_t<T, E>&& input) const noexcept {
            if (input.has_error()) return output_t(error_tag, std::move(input).error());
            return create(std::integral_constant<bool, captures_exception>{}, std::move(input));
        }

        template <typename A = awaitable, typename ... Args,
            std::enable_if_t<std::conditional_t<allow_throwing_ctor,
                std::is_constructible<A, Args&&...>,
                std::is_nothrow_constructible<A, Args&&...>>::value>* = nullptr>
        result_t<typename awaitable::access_delegate, node_error_t> operator()(Args&& ... param) const noexcept {
            return create(std::integral_constant<bool, captures_exception>{}, std::forward<Args>(param)...);
        }
    };

    template <typename T>
    struct is_awaitable_factory : std::false_type {};

    template <typename awaitable>
    struct is_awaitable_factory<awaitable_factory<awaitable>> : std::true_type {};

    template <typename T>
    constexpr bool is_awaitable_factory_v = is_awaitable_factory<T>::value;

}

#endif // FLUX_FOUNDRY_FLOW_AWAITABLE_H
