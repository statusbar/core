#pragma once

// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

/// Compile-time string DSL for defining state machine transition tables.
///
/// A consteval parser turns an arrow-grammar description into the exact
/// TransitionTable<Def> the hand-written builder lambdas produce — same
/// engine, same DOT/Markdown generation, same observers. The grammar reads
/// like the transition list in a spec document (and like the DOT output the
/// library generates):
///
///   # comments run to end of line; blank lines are ignored
///   state Running { entry: start_stream, exit: stop_stream }
///
///   Idle    -> Running : Go   / log_go
///   Running -> Idle    : Stop
///   Running -> Running : Kick            # self-loop; hooks re-run
///   Start   -> Idle    : UCT  / init
///
/// Line forms:
///   FROM -> TO : EVENT [/ ACTION]          one transition per line
///   state NAME { entry: FN [, exit: FN] }  per-state hooks (either or both,
///                                          in either order, one line)
///
/// Name resolution is fully compile-time and needs no C++26 reflection:
///   - State and event names resolve through EnumNamesFor (the existing
///     source_location-based enum reflection in sm_base.hpp).
///   - Action and hook names resolve through a caller-supplied registry:
///     list the functions once and the names are extracted automatically:
///
///       using A = sm::DslActions<Def, init, log_go, start_stream, stop_stream>;
///       inline constexpr auto table = sm::parse_transition_table<Def, A>(R"(
///           ...grammar...
///       )");
///
/// Errors (unknown state/event/action name, syntax error, duplicate
/// transition or hook) fail the build: the parser calls a deliberately
/// non-constexpr function whose name states the problem, so the compiler's
/// constant-evaluation backtrace reads e.g. "call to non-constexpr function
/// 'statusbar::sm::detail::dsl_unknown_event_name'" at the offending
/// parse_transition_table call.
///
/// Phase 2 (when a P2996-reflection toolchain is adopted): the name
/// resolution internals swap to std::meta::enumerators_of / identifier_of —
/// the grammar and this API stay unchanged.

#include "statusbar/sm/sm_base.hpp"
#include "statusbar/sm/sm_core.hpp"

#include <array>
#include <cstddef>
#include <string_view>

namespace statusbar::sm {

//
// Action registry
//

/// One DSL-resolvable action: a name and the function it binds to.
template <typename Context>
struct DslActionEntry
{
    std::string_view name{};
    void (*fn)(Context&, TimePoint){nullptr};
};

/// The action registry for a machine: list every transition action and
/// entry/exit hook function once; names are extracted at compile time via
/// function_name. Order does not matter.
template <typename Def, auto... Fns>
struct DslActions
{
    using Context = typename Def::Context;
    static constexpr std::array<DslActionEntry<Context>, sizeof...(Fns)> table{DslActionEntry<Context>{function_name<Fns>, Fns}...};
};

namespace detail {

// Deliberately non-constexpr: calling any of these during constant
// evaluation fails the build, and the function's name is the diagnostic.
[[noreturn]] inline void dsl_unknown_state_name()
{
    __builtin_trap();
}
[[noreturn]] inline void dsl_unknown_event_name()
{
    __builtin_trap();
}
[[noreturn]] inline void dsl_unknown_action_name()
{
    __builtin_trap();
}
[[noreturn]] inline void dsl_syntax_error()
{
    __builtin_trap();
}
[[noreturn]] inline void dsl_duplicate_transition()
{
    __builtin_trap();
}
[[noreturn]] inline void dsl_duplicate_hook()
{
    __builtin_trap();
}

consteval auto dsl_is_space(char c) -> bool
{
    return (c == ' ') || (c == '\t') || (c == '\r');
}

consteval auto dsl_is_ident_char(char c) -> bool
{
    return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) || (c == '_');
}

consteval auto dsl_trim(std::string_view s) -> std::string_view
{
    while ((!s.empty()) && dsl_is_space(s.front())) {
        s.remove_prefix(1);
    }
    while ((!s.empty()) && dsl_is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

/// Cursor over one line of DSL text.
struct DslCursor
{
    std::string_view line;
    size_t pos{0};

    consteval void skip_spaces()
    {
        while ((pos < line.size()) && dsl_is_space(line[pos])) {
            ++pos;
        }
    }

    /// Read an identifier; empty result means "no identifier here".
    consteval auto read_ident() -> std::string_view
    {
        skip_spaces();
        size_t const start = pos;
        while ((pos < line.size()) && dsl_is_ident_char(line[pos])) {
            ++pos;
        }
        return line.substr(start, pos - start);
    }

    /// Consume an exact token (after skipping spaces); false if absent.
    consteval auto consume(std::string_view token) -> bool
    {
        skip_spaces();
        if (line.substr(pos).starts_with(token)) {
            pos += token.size();
            return true;
        }
        return false;
    }

    [[nodiscard]] consteval auto at_end() -> bool
    {
        skip_spaces();
        return pos >= line.size();
    }
};

/// Resolve an enum name via the EnumNamesFor reflection table.
template <typename E>
consteval auto dsl_state_value(std::string_view name) -> E
{
    using Names = EnumNamesFor<E, E::Count>;
    for (size_t i = 0; i < Names::size; ++i) {
        if (Names::names[i] == name) {
            return static_cast<E>(i);
        }
    }
    dsl_unknown_state_name();
}

template <typename E>
consteval auto dsl_event_value(std::string_view name) -> E
{
    using Names = EnumNamesFor<E, E::Count>;
    for (size_t i = 0; i < Names::size; ++i) {
        if (Names::names[i] == name) {
            return static_cast<E>(i);
        }
    }
    dsl_unknown_event_name();
}

/// Resolve an action/hook name via the caller's DslActions registry.
template <typename Actions>
consteval auto dsl_action(std::string_view name) -> DslActionEntry<typename Actions::Context>
{
    for (auto const& entry : Actions::table) {
        if (entry.name == name) {
            return entry;
        }
    }
    dsl_unknown_action_name();
}

/// Read an identifier that has to be there; a syntax error when it is not.
consteval auto dsl_read_name(DslCursor& c) -> std::string_view
{
    auto const name = c.read_ident();
    if (name.empty()) {
        dsl_syntax_error();
    }
    return name;
}

/// Consume a token that has to be there; a syntax error when it is not.
consteval void dsl_expect(DslCursor& c, std::string_view token)
{
    if (!c.consume(token)) {
        dsl_syntax_error();
    }
}

/// A syntax error when anything but spaces is left on the line.
consteval void dsl_expect_end(DslCursor& c)
{
    if (!c.at_end()) {
        dsl_syntax_error();
    }
}

/// The three names of `FROM -> TO : EVENT`.
struct DslTransitionNames
{
    std::string_view from;
    std::string_view to;
    std::string_view event;
};

/// Read `FROM -> TO : EVENT` from the cursor.
consteval auto dsl_read_transition_names(DslCursor& c) -> DslTransitionNames
{
    auto const from = dsl_read_name(c);
    dsl_expect(c, "->");
    auto const to = dsl_read_name(c);
    dsl_expect(c, ":");
    auto const event = dsl_read_name(c);
    return {.from = from, .to = to, .event = event};
}

/// Make the transition to the state named `to_name`, with the action of
/// the optional `/ ACTION` that follows on the cursor.
template <typename Def, typename Actions>
consteval auto dsl_read_transition(DslCursor& c, std::string_view to_name) -> Transition<typename Def::Context, typename Def::State>
{
    Transition<typename Def::Context, typename Def::State> tr{};
    tr.next_state = dsl_state_value<typename Def::State>(to_name);
    tr.valid = true;
    if (c.consume("/")) {
        auto const entry = dsl_action<Actions>(dsl_read_name(c));
        tr.action = entry.fn;
        tr.action_name = entry.name;
    }
    return tr;
}

/// Put a transition in the table at the state and event that are named;
/// an error when the table already holds one there.
template <typename Def>
consteval void dsl_add_transition(
    TransitionTable<Def>& t, DslTransitionNames const& names, Transition<typename Def::Context, typename Def::State> const& tr)
{
    auto const from = dsl_state_value<typename Def::State>(names.from);
    auto const event = dsl_event_value<typename Def::Event>(names.event);
    if (t.get(from, event).is_valid()) {
        dsl_duplicate_transition();
    }
    t.at(from, event) = tr;
}

/// Parse `FROM -> TO : EVENT [/ ACTION]` into the table.
template <typename Def, typename Actions>
consteval void dsl_parse_transition(TransitionTable<Def>& t, std::string_view line)
{
    DslCursor c{.line = line};
    auto const names = dsl_read_transition_names(c);
    auto const tr = dsl_read_transition<Def, Actions>(c, names.to);
    dsl_expect_end(c);
    dsl_add_transition(t, names, tr);
}

/// Read `state NAME {` from the cursor.
/// @return NAME
consteval auto dsl_read_state_name(DslCursor& c) -> std::string_view
{
    if (c.read_ident() != "state") {
        dsl_syntax_error();
    }
    auto const state_name = dsl_read_name(c);
    dsl_expect(c, "{");
    return state_name;
}

/// Parse one `entry: FN` or `exit: FN` into a state's hook.
template <typename Def, typename Actions>
consteval void dsl_parse_state_hook(TransitionTable<Def>& t, typename Def::State state, DslCursor& c)
{
    auto const key = c.read_ident();
    dsl_expect(c, ":");
    auto const entry = dsl_action<Actions>(dsl_read_name(c));
    if (key == "entry") {
        if (t.get_entry_hook(state).is_set()) {
            dsl_duplicate_hook();
        }
        t.on_entry(state) = StateHook<typename Def::Context>{.fn = entry.fn, .name = entry.name};
    } else if (key == "exit") {
        if (t.get_exit_hook(state).is_set()) {
            dsl_duplicate_hook();
        }
        t.on_exit(state) = StateHook<typename Def::Context>{.fn = entry.fn, .name = entry.name};
    } else {
        dsl_syntax_error();
    }
}

/// Parse `state NAME { entry: FN [, exit: FN] }` (either or both keys,
/// either order) into the table's hook arrays.
template <typename Def, typename Actions>
consteval void dsl_parse_state_hooks(TransitionTable<Def>& t, std::string_view line)
{
    DslCursor c{.line = line};
    auto const state = dsl_state_value<typename Def::State>(dsl_read_state_name(c));
    bool first = true;
    while (!c.consume("}")) {
        if ((!first) && (!c.consume(","))) {
            dsl_syntax_error();
        }
        first = false;
        dsl_parse_state_hook<Def, Actions>(t, state, c);
    }
    dsl_expect_end(c);
}

}  // namespace detail

/// Parse a DSL description (see the file comment for the grammar) into a
/// TransitionTable<Def>. Evaluated entirely at compile time; any grammar or
/// name error fails the build via a named non-constexpr call.
template <typename Def, typename Actions = DslActions<Def>>
consteval auto parse_transition_table(std::string_view src) -> TransitionTable<Def>
{
    TransitionTable<Def> t{};

    size_t pos = 0;
    while (pos <= src.size()) {
        size_t eol = src.find('\n', pos);
        if (eol == std::string_view::npos) {
            eol = src.size();
        }
        std::string_view line = src.substr(pos, eol - pos);
        pos = eol + 1;

        auto const hash = line.find('#');
        if (hash != std::string_view::npos) {
            line = line.substr(0, hash);
        }
        line = detail::dsl_trim(line);
        if (line.empty()) {
            continue;
        }

        if (line.starts_with("state ") || line.starts_with("state\t")) {
            detail::dsl_parse_state_hooks<Def, Actions>(t, line);
        } else {
            detail::dsl_parse_transition<Def, Actions>(t, line);
        }
    }

    return t;
}

}  // namespace statusbar::sm
