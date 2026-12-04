//
// Created by nathan on 2025/8/13.
//

#ifndef FLUX_FOUNDRY_TRAITS_H
#define FLUX_FOUNDRY_TRAITS_H

#include <cstddef>
#include <type_traits>
#include <memory>
#include <cassert>

#ifndef FLUX_FOUNDRY_NO_EXCEPTION_STRICT
#define FLUX_FOUNDRY_NO_EXCEPTION_STRICT 0
#endif

#define FLUX_FOUNDRY_CPP_14 201402L
#define FLUX_FOUNDRY_CPP_17 201703L
#define FLUX_FOUNDRY_CPP_20 202002L

#if defined(_MSVC_LANG)
    #define FLUX_FOUNDRY_CPP_VER _MSVC_LANG
#elif defined(__cplusplus)
    #define FLUX_FOUNDRY_CPP_VER __cplusplus
#else
    #define FLUX_FOUNDRY_CPP_VER 0L
#endif

#define FLUX_FOUNDRY_CPP_AT_LEAST(ver) (FLUX_FOUNDRY_CPP_VER >= FLUX_FOUNDRY_CPP_##ver)
#define FLUX_FOUNDRY_CPP_AT_MOST(ver)  (FLUX_FOUNDRY_CPP_VER <= FLUX_FOUNDRY_CPP_##ver)

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#  define FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS 1
#else
#  define FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS 0
#endif

#ifndef FLUX_FOUNDRY_HAS_EXCEPTIONS
#  if !FLUX_FOUNDRY_COMPILER_HAS_EXCEPTIONS && FLUX_FOUNDRY_NO_EXCEPTION_STRICT
#    define FLUX_FOUNDRY_HAS_EXCEPTIONS 0
#  else
#    define FLUX_FOUNDRY_HAS_EXCEPTIONS 1
#  endif
#endif

#if FLUX_FOUNDRY_CPP_AT_LEAST(20)
#  define LIKELY_IF(expr) if ((expr)) [[likely]]
#  define UNLIKELY_IF(expr) if ((expr)) [[unlikely]]
#else
#  if defined(__GNUC__) || defined(__clang__)
#    define LIKELY_IF(expr) if (__builtin_expect(!!(expr), 1))
#    define UNLIKELY_IF(expr) if (__builtin_expect(!!(expr), 0))
#else
#    define LIKELY_IF(expr)   if (expr)
#    define UNLIKELY_IF(expr) if (expr)
#endif
#endif

#if defined(__GNUC__) || defined(__clang__)
#define FORCE_INLINE inline __attribute__((always_inline))
#elif defined(_MSC_VER)
#define FORCE_INLINE __forceinline
#else
#define FORCE_INLINE inline
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define TS_EMPTY_BASES __declspec(empty_bases)
#else
#define TS_EMPTY_BASES
#endif

#if defined(__has_feature)
#  if __has_feature(thread_sanitizer)
#    define FLUX_FOUNDRY_WITH_TSAN 1
#  endif
#endif

#if !defined(FLUX_FOUNDRY_WITH_TSAN)
#  if defined(__SANITIZE_THREAD__)
#    define FLUX_FOUNDRY_WITH_TSAN 1
#  else
#    define FLUX_FOUNDRY_WITH_TSAN 0
#  endif
#endif

#ifndef FLUX_FOUNDRY_USE_TYPE_ERASE_STATIC_POOL
#define FLUX_FOUNDRY_USE_TYPE_ERASE_STATIC_POOL 1
#endif

#ifndef FLUX_FOUNDRY_PADDED_DEFAULT_CACHE_ALIGN
#define FLUX_FOUNDRY_PADDED_DEFAULT_CACHE_ALIGN 1
#endif

#ifndef FLUX_FOUNDRY_FLOW_CONTROLLER_CACHE_ALIGN
#define FLUX_FOUNDRY_FLOW_CONTROLLER_CACHE_ALIGN 1
#endif

#ifndef FLUX_FOUNDRY_FLOW_CONTROLLER_ALIGNED_ALLOC
#define FLUX_FOUNDRY_FLOW_CONTROLLER_ALIGNED_ALLOC 1
#endif

#ifndef FLUX_FOUNDRY_AWAITABLE_POOL_SLOT_COUNT
#define FLUX_FOUNDRY_AWAITABLE_POOL_SLOT_COUNT 256
#endif

// Registry slots fit in eight bits. This value selects a pointer array per owner
// instead of a fixed number of intrusive lanes. Keep TU configuration consistent.
#define FLUX_FOUNDRY_POOL_PER_OWNER_ROUTES 256
#ifndef FLUX_FOUNDRY_AWAITABLE_POOL_ROUTE_COUNT
#define FLUX_FOUNDRY_AWAITABLE_POOL_ROUTE_COUNT FLUX_FOUNDRY_POOL_PER_OWNER_ROUTES
#endif

// Identity-routed awaitable pooling. Keep consistent across translation units.
#ifndef FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL
#define FLUX_FOUNDRY_AWAITABLE_IDENTITY_POOL 1
#endif

#ifndef FLUX_FOUNDRY_CACHE_LINE_SIZE
#  if defined(__APPLE__) && defined(__aarch64__)
#    define FLUX_FOUNDRY_CACHE_LINE_SIZE 128
#  else
#    define FLUX_FOUNDRY_CACHE_LINE_SIZE 64
#  endif
#endif

#ifndef FLUX_FOUNDRY_OPTIMIZED_ALIGN
#  if defined(__APPLE__) && defined(__aarch64__)
#    define FLUX_FOUNDRY_OPTIMIZED_ALIGN 64
#  else
#    define FLUX_FOUNDRY_OPTIMIZED_ALIGN FLUX_FOUNDRY_CACHE_LINE_SIZE
#  endif
#endif

namespace flux_foundry {
    // CACHE_LINE_SIZE reflects the hardware line size. OPTIMIZED_ALIGN is the
    // empirically better default padding/alignment for hot runtime structures.
    static constexpr size_t CACHE_LINE_SIZE = FLUX_FOUNDRY_CACHE_LINE_SIZE;
    static constexpr size_t OPTIMIZED_ALIGN = FLUX_FOUNDRY_OPTIMIZED_ALIGN;

    template <typename T>
    struct is_shared_ptr_impl : std::false_type {};

    template <typename T>
    struct is_shared_ptr_impl<std::shared_ptr<T>> : std::true_type {};

    template <typename T>
    struct is_shared_ptr : is_shared_ptr_impl<std::remove_cv_t<std::remove_reference_t<T>>> {};

    template <typename T>
    constexpr bool is_shared_ptr_v = is_shared_ptr<T>::value;

    template <typename...>
    struct type_list { };

    template <typename T, typename... Args>
    struct is_self_constructing : std::false_type { };

    template <typename T, typename U>
    struct is_self_constructing<T, U> : std::is_same<T, std::decay_t<U>> { };

    template <size_t N>
    struct in_place_index {};

#if FLUX_FOUNDRY_CPP_AT_LEAST(17)
    using std::invoke_result;
    using std::invoke_result_t;
#else
    template <typename F, typename ... A>
    using invoke_result = std::result_of<F(A...)>;

    template <typename F, typename ... A>
    using invoke_result_t = std::result_of_t<F(A...)>;
#endif

#if FLUX_FOUNDRY_CPP_AT_LEAST(20)
    using std::type_identity;
#else
    template <typename T>
    struct type_identity { using type = T; };
#endif

#if FLUX_FOUNDRY_CPP_AT_MOST(14)
    template <typename T>
    struct negation : std::integral_constant<bool, !T::value> {};

    template <typename ...>
    struct conjunction : std::true_type {};

    template <typename head>
    struct conjunction <head> : head {};

    template <typename head, typename ... tail>
    struct conjunction<head, tail...> :
        std::conditional_t<bool(head::value), conjunction<tail...>, head> {
    };

    template <typename ... Ts>
    constexpr bool conjunction_v = conjunction<Ts...>::value;

    template <typename ...>
    struct disjunction : std::false_type {};

    template <typename head>
    struct disjunction <head> : head {};

    template <typename head, typename ... tail>
    struct disjunction<head, tail...> :
        std::conditional_t<static_cast<bool>(head::value), head, disjunction<tail...>> {
    };

    template <typename ... Ts>
    constexpr bool disjunction_v = disjunction<Ts...>::value;

    namespace swap_adl_tests {
        using std::swap;

        template <typename, typename>
        auto can_swap(...) noexcept(false) -> std::false_type;

        template <typename T, typename U>
        auto can_swap(int) noexcept(noexcept(swap(std::declval<T>(), std::declval<U>()))
            && noexcept(swap(std::declval<U>(), std::declval<T>())))
            -> decltype(
                swap(std::declval<T>(), std::declval<U>()),
                swap(std::declval<U>(), std::declval<T>()),
                std::true_type{}
            );

        template <typename T, typename U, bool = decltype(can_swap<T, U>(0))::value>
        struct is_nothrow_swappable_helper : std::false_type {
        };

        template <typename T, typename U>
        struct is_nothrow_swappable_helper<T, U, true>
            : std::integral_constant<bool,
                noexcept(swap(std::declval<T>(), std::declval<U>()))
                && noexcept(swap(std::declval<U>(), std::declval<T>()))> {
        };
    }

#if defined(_MSVC_STL_VERSION)
    namespace swap_adl_only {
        // The MSVC STL leaves its scalar std::swap fallback unconstrained in C++14.
        // Block that signature even when ADL finds it via an associated std type.
        template <typename T> void swap(T&, T&) = delete;

        template <typename T, bool Nothrow, typename = void>
        struct probe : std::false_type {};

        template <typename T, bool Nothrow>
        struct probe<T, Nothrow, decltype(void(swap(std::declval<T&>(), std::declval<T&>())))>
            : std::integral_constant<bool, !Nothrow || noexcept(swap(std::declval<T&>(), std::declval<T&>()))> {};
    }

    template <typename T, typename U>
    using needs_adl_only = conjunction<std::is_same<T, U>, negation<std::is_array<std::remove_reference_t<T>>>,
        negation<conjunction<std::is_move_constructible<std::remove_reference_t<T>>,
            std::is_move_assignable<std::remove_reference_t<T>>>>>;
#endif

    template<class T, class U = T>
    struct is_swappable :
#if defined(_MSVC_STL_VERSION)
        std::conditional_t<needs_adl_only<T, U>::value, swap_adl_only::probe<T, false>,
            decltype(swap_adl_tests::can_swap<T&, U&>(0))>
#else
        decltype(swap_adl_tests::can_swap<T&, U&>(0))
#endif
    {
    };

    template <typename R, typename... Args>
    struct is_swappable<R (*)(Args...)> : std::true_type { };

    template<class T, std::size_t N>
    struct is_swappable<T[N], T[N]> : decltype(swap_adl_tests::can_swap<T(&)[N], T(&)[N]>(0)) {
    };

    template<class T, class U = T>
    struct is_nothrow_swappable :
#if defined(_MSVC_STL_VERSION)
        std::conditional_t<needs_adl_only<T, U>::value, swap_adl_only::probe<T, true>,
            swap_adl_tests::is_nothrow_swappable_helper<T&, U&>>
#else
        swap_adl_tests::is_nothrow_swappable_helper<T&, U&>
#endif
    {
    };

    template <typename R, typename... Args>
    struct is_nothrow_swappable<R (*)(Args...)> : std::true_type { };

    template <typename... Us>
    struct is_swappable <type_list<Us...>> : conjunction<is_swappable<Us>...> { };

    template <typename... Us>
    struct is_nothrow_swappable <type_list<Us...>> : conjunction<is_nothrow_swappable<Us>...> { };

    template <typename ... >
    struct void_ { using type = void; };

    template <typename ...  Ts>
    using void_t = typename void_<Ts...>::type;
#else
    using std::void_t;
    using std::conjunction;
    using std::conjunction_v;
    using std::disjunction;
    using std::disjunction_v;
    using std::negation;
    using std::is_swappable;
    using std::is_nothrow_swappable;
#endif

    template <typename T>
    constexpr static bool negation_v = negation<T>::value;

    // A storage transfer must be constructible even when the destination has no live T.
#if FLUX_FOUNDRY_HAS_EXCEPTIONS
    template <typename T, typename... Args> using storage_constructible = std::is_constructible<T, Args...>;
    template <typename T> using storage_copy_constructible = std::is_copy_constructible<T>;
    template <typename T> using storage_move_constructible = std::is_move_constructible<T>;
#else
    template <typename T, typename... Args> using storage_constructible = std::is_nothrow_constructible<T, Args...>;
    template <typename T> using storage_copy_constructible = std::is_nothrow_copy_constructible<T>;
    template <typename T> using storage_move_constructible = std::is_nothrow_move_constructible<T>;
#endif

    template <typename T>
    struct can_strong_replace
        : disjunction<std::is_nothrow_move_assignable<T>, std::is_nothrow_copy_assignable<T>,
              std::is_nothrow_move_constructible<T>, std::is_nothrow_copy_constructible<T>> {
    };

    template <typename T>
    struct can_strong_move_or_copy_constructible
        : disjunction<std::is_nothrow_move_constructible<T>, 
            std::is_nothrow_copy_constructible<T>> {
    };

    template <typename T, typename ... Args>
    struct is_aggregate_constructible_impl {
    private:
        template <typename U>
        static auto test(int) -> decltype(U{std::declval<Args>()...}, std::true_type{});

        template <typename ...>
        static auto test(...) -> std::false_type;
    public:
        constexpr static bool value = decltype(test<T>(0))::value;
    };
    template <typename T, typename ... Args>
    struct is_aggregate_constructible : std::integral_constant<bool, is_aggregate_constructible_impl<T, Args...>::value> {};

    template <typename T, typename, typename ... Args>
    struct is_nothrow_aggregate_constructible_impl : std::false_type {};

    template <typename T, typename ... Args>
    struct is_nothrow_aggregate_constructible_impl<T,
            void_t<decltype(T{std::declval<Args>()...})>, Args...>
        : std::integral_constant<bool, noexcept(T{std::declval<Args>()...})> {};

    template <typename T, typename ... Args>
    struct is_nothrow_aggregate_constructible :
        is_nothrow_aggregate_constructible_impl<T, void, Args...> {};

    template <typename T, typename ... Args>
    constexpr bool is_aggregate_constructible_v = is_aggregate_constructible<T, Args...>::value;

    template <typename T, typename ... Args>
    constexpr bool is_nothrow_aggregate_constructible_v = is_nothrow_aggregate_constructible<T, Args...>::value;

    template <typename ... Ts>
    struct is_all_the_same : std::true_type { };

    template <typename H, typename ... Ts>
    struct is_all_the_same<H, Ts...> : conjunction<std::is_same<std::decay_t<H>, std::decay_t<Ts>>...> { };

    template <typename ... Ts>
    constexpr bool is_all_the_same_v = is_all_the_same<Ts...>::value;
}

#endif //__TASK_DEFS_H__
