#pragma once

// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/sm/sm_base.hpp"
#include "statusbar/sm/sm_core.hpp"

#include <cstddef>
#include <string_view>

namespace statusbar::sm {

namespace detail {

/// Append one cell of a Markdown table row: a space, the text, and the bar
/// that closes the cell.
template <size_t Capacity>
constexpr void append_markdown_cell(FixedString<Capacity>& out, std::string_view text)
{
    out.append(" ");
    out.append(text);
    out.append(" |");
}

/// Append the cell of a state hook: its name as a call, or "-" when the
/// hook is not set.
template <size_t Capacity, typename Hook>
constexpr void append_markdown_hook_cell(FixedString<Capacity>& out, Hook const& hook)
{
    out.append(" ");
    if (hook.is_set()) {
        out.append(hook.name);
        out.append("()");
    } else {
        out.append("-");
    }
    out.append(" |");
}

/// Append a state's row of the "State hooks" table, when the state has an
/// entry hook or an exit hook.
template <typename Machine, size_t Capacity>
constexpr void append_markdown_hooks_row(FixedString<Capacity>& out, typename Machine::State state)
{
    auto const& entry_hook = Machine::table.get_entry_hook(state);
    auto const& exit_hook = Machine::table.get_exit_hook(state);
    if (entry_hook.is_set() || exit_hook.is_set()) {
        out.append("|");
        append_markdown_cell(out, Machine::state_name(state));
        append_markdown_hook_cell(out, entry_hook);
        append_markdown_hook_cell(out, exit_hook);
        out.append("\n");
    }
}

/// Append the "State hooks" table and the blank line after it.
template <typename Machine, size_t Capacity>
constexpr void append_markdown_hooks_table(FixedString<Capacity>& out)
{
    out.append("| State | Entry | Exit |\n");
    out.append("|-------|-------|------|\n");
    for (size_t i = 0; i < Machine::num_states; ++i) {
        append_markdown_hooks_row<Machine>(out, static_cast<typename Machine::State>(i));
    }
    out.append("\n");
}

/// Append the header row `| Event | State1 | State2 | ...` and the
/// separator row `|-------|--------|--------|...` of the transition table.
template <typename Machine, size_t Capacity>
constexpr void append_markdown_header(FixedString<Capacity>& out)
{
    out.append("| Event |");
    for (size_t state = 0; state < Machine::num_states; ++state) {
        append_markdown_cell(out, Machine::state_name(static_cast<typename Machine::State>(state)));
    }
    out.append("\n");
    out.append("|-------|");
    for (size_t state = 0; state < Machine::num_states; ++state) {
        out.append("--------|");
    }
    out.append("\n");
}

/// Append the cell of one state and event: `action()<br/>-> Next`,
/// `-> Next` without an action, or `-x-` where there is no transition.
template <typename Machine, size_t Capacity>
constexpr void append_markdown_transition_cell(
    FixedString<Capacity>& out, typename Machine::State state, typename Machine::Event event)
{
    auto const& t = Machine::table.get(state, event);
    out.append(" ");
    if (!t.is_valid()) {
        out.append("-x-");
    } else {
        if (!t.action_name.empty()) {
            out.append(t.action_name);
            out.append("()<br/>");
        }
        out.append("-> ");
        out.append(Machine::state_name(t.next_state));
    }
    out.append(" |");
}

/// Append an event's row of the transition table: one cell for each state.
template <typename Machine, size_t Capacity>
constexpr void append_markdown_event_row(FixedString<Capacity>& out, typename Machine::Event event)
{
    out.append("|");
    append_markdown_cell(out, Machine::event_name(event));
    for (size_t state = 0; state < Machine::num_states; ++state) {
        append_markdown_transition_cell<Machine>(out, static_cast<typename Machine::State>(state), event);
    }
    out.append("\n");
}

}  // namespace detail

/// Generate Markdown table from a StateMachine type
/// Columns: states, Rows: events
/// Cell format: action() (if any) / next_state, or "-x-" if no transition
/// When any state has entry/exit hooks, a "State hooks" table is emitted
/// above the transition table.
/// Template parameters:
///   - Machine: the StateMachine type (provides table, state_name, event_name, etc.)
///   - Capacity: maximum output size (default 16384)
template <typename Machine, size_t Capacity = 16384>
constexpr auto generate_markdown_table() -> FixedString<Capacity>
{
    FixedString<Capacity> out;
    // Optional state-hooks table (only when the machine defines any hooks)
    if constexpr (Machine::has_hooks) {
        detail::append_markdown_hooks_table<Machine>(out);
    }
    detail::append_markdown_header<Machine>(out);
    // Data rows: one per event
    for (size_t event = 0; event < Machine::num_events; ++event) {
        detail::append_markdown_event_row<Machine>(out, static_cast<typename Machine::Event>(event));
    }
    return out;
}

}  // namespace statusbar::sm
