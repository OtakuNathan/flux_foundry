// Generated from test/model/dynamic_group.inc by check_dynamic_group.py
#ifndef FLUX_FOUNDRY_DYNAMIC_GROUP_GRAPH_H
#define FLUX_FOUNDRY_DYNAMIC_GROUP_GRAPH_H
namespace flux_foundry { namespace detail {
struct dynamic_group_graph {
    enum class phase { Running, Stopping, Closed, Invalid };
    enum class event { Launch, Fail, Drain, Win, Finish, Cancel };
    static constexpr phase initial = phase::Running;
    static constexpr phase next(phase p, event e) noexcept {
        if (p == phase::Running && e == event::Launch) return phase::Running;
        if (p == phase::Running && e == event::Fail) return phase::Stopping;
        if (p == phase::Stopping && e == event::Drain) return phase::Closed;
        if (p == phase::Running && e == event::Win) return phase::Closed;
        if (p == phase::Running && e == event::Finish) return phase::Closed;
        if (p == phase::Running && e == event::Cancel) return phase::Closed;
        if (p == phase::Stopping && e == event::Cancel) return phase::Closed;
        return phase::Invalid;
    }
};
}}
#endif
