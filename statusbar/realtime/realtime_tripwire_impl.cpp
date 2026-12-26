// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

/// Implementation of large non-template functions extracted from realtime_tripwire.hpp

#include "statusbar/realtime/realtime_tripwire.hpp"
#include "statusbar/status/catch_or_status.hpp"

namespace statusbar::realtime {

auto build_trace_arg_specs(TraceConfig& config) -> statusbar::args::ArgumentSpecs
{
    statusbar::args::ArgumentSpecs specs;
    specs.add<std::string>(
        "tracer", "Tracer for wake latency trips (wakeup_rt, preemptirqsoff)", config.tracer, [&](auto v) -> void {
            config.tracer = std::move(v);
        });
    specs.add<std::string>(
        "duration_tracer", "Tracer for duration trips (function_graph, function)", config.duration_tracer, [&](auto v) -> void {
            config.duration_tracer = std::move(v);
        });
    specs.add<int>("cpu", "CPU to trace", config.cpu, [&](auto v) -> void { config.cpu = v; });
    specs.add<int>("buffer_kb", "Trace buffer size in KB", config.buffer_kb, [&](auto v) -> void { config.buffer_kb = v; });
    specs.add<std::string>(
        "out_dir", "Directory for trace output files", config.out_dir, [&](auto v) -> void { config.out_dir = std::move(v); });
    specs.add<std::string>("tr_root", "Tracefs root path", config.tr_root, [&](auto v) -> void { config.tr_root = std::move(v); });
    specs.add<int64_t>(
        "tripwire_threshold_ns",
        "Tripwire threshold for wake latency in nanoseconds",
        config.tripwire_threshold_ns,
        [&](auto v) -> void { config.tripwire_threshold_ns = v; });
    specs.add<int64_t>(
        "tripwire_duration_threshold_ns",
        "Tripwire threshold for callback duration in nanoseconds (0=disabled)",
        config.tripwire_duration_threshold_ns,
        [&](auto v) -> void { config.tripwire_duration_threshold_ns = v; });
    specs.add<bool>(
        "enable_tracing",
        "Enable ftrace tracing (false=zero-overhead tripwire only, no trace capture)",
        config.enable_tracing,
        [&](auto v) -> void { config.enable_tracing = v; });
    return specs;
}

auto monitor_tripwire(
    TraceController& controller,
    Tripwire& tripwire,
    statusbar::itc::StopToken* shutdown_token,
    std::atomic<bool>* running_flag,
    int poll_interval_us) -> std::thread
{
    return std::thread([&controller, &tripwire, shutdown_token, running_flag, poll_interval_us]() -> void {
        // `run_guarded`'s label names the thread in our own diagnostics; this
        // names it for top -H, perf and a core dump, which is where a missed
        // deadline is usually being investigated from.
        set_current_thread_name("rt-tripwire");
        // Exception barrier: a thread entry must never let an exception escape
        // (that calls std::terminate and aborts the process). The body is
        // effectively no-throw today, but run_guarded keeps it that way if a
        // future change introduces a throwing call.
        run_guarded("rt tripwire monitor", [&]() -> void {
            // Poll event_ready() (the triple buffer's can_consume) rather
            // than has_fired(): can_consume only flips true after the
            // producer's publish() completes, so the consumed event is
            // always whole — no torn read between the latch and payload.
            while (!tripwire.event_ready()) {
                // Local running flag allows direct stop() without global shutdown
                if ((running_flag != nullptr) && (!running_flag->load(std::memory_order_acquire))) {
                    break;
                }
                // Stop token signals shutdown
                if ((shutdown_token != nullptr) && shutdown_token->stop_requested()) {
                    break;
                }
                ::usleep(static_cast<useconds_t>(poll_interval_us));
            }

            if (!tripwire.event_ready()) {
                return;  // Clean shutdown without the tripwire firing
            }

            TripwireEvent const ev = tripwire.consume_event();

            char buf[256];
            if (ev.fired_on_duration) {
                std::snprintf(
                    buf,
                    sizeof(buf),
                    "rt_duration_exceeded tick=%" PRIu64 " duration_ns=%" PRId64 " duration_us=%.3f",
                    ev.tick,
                    ev.duration_ns,
                    static_cast<double>(ev.duration_ns) / 1000.0);
            } else {
                std::snprintf(
                    buf,
                    sizeof(buf),
                    "rt_late tick=%" PRIu64 " late_ns=%" PRId64 " late_us=%.3f now_ns=%" PRId64 " sched_ns=%" PRId64,
                    ev.tick,
                    ev.late_ns,
                    static_cast<double>(ev.late_ns) / 1000.0,
                    ev.now_ns,
                    ev.sched_ns);
            }

            controller.capture(buf);
        });
    });
}

namespace {

/// The path of a tracefs file under the configured root.
auto tracefs_path(TraceConfig const& cfg, std::string const& leaf) -> std::string
{
    return cfg.tr_root + "/" + leaf;
}

/// Write text to a tracefs file under the configured root.
auto write_tracefs(TraceConfig const& cfg, std::string const& leaf, std::string_view text) -> bool
{
    return detail::write_text(tracefs_path(cfg, leaf).c_str(), text);
}

/// Disable tracing and set tracer to nop (no-op) for zero overhead
auto switch_tracing_off(TraceConfig const& cfg) -> void
{
    (void)write_tracefs(cfg, "tracing_on", "0\n");
    (void)write_tracefs(cfg, "current_tracer", "nop\n");
}

/// The tracing_cpumask bit of the configured CPU.
///
/// cpu mask: bit cpu -> hex
/// CPU3 => 0x8. Clamp to [0, 31] so we never invoke UB by shifting
/// past the width of `unsigned`. CPUs >= 32 require comma-separated
/// bitmask groups in /sys/.../tracing_cpumask, which this code path
/// doesn't generate — better to refuse than to emit a malformed mask.
auto cpu_mask(TraceConfig const& cfg) noexcept -> unsigned
{
    int const cpu_bit = ((cfg.cpu < 0) || (cfg.cpu > 31)) ? 0 : cfg.cpu;
    return 1U << static_cast<unsigned>(cpu_bit);
}

/// The CPU mask as tracing_cpumask takes it: hex, then a newline.
auto cpu_mask_hex(TraceConfig const& cfg) -> std::string
{
    char mask_hex[64];
    std::snprintf(mask_hex, sizeof(mask_hex), "%x\n", cpu_mask(cfg));
    return mask_hex;
}

/// Stop tracing, then set the CPU mask, the buffer size and the tracer.
///
/// Always use the wake latency tracer (wakeup_rt) during operation.
/// The duration_tracer (function_graph) has too much overhead for realtime use.
/// If duration threshold trips, we capture what we can from the wake latency tracer.
auto configure_tracer(TraceConfig const& cfg) -> bool
{
    bool ok = true;
    ok &= write_tracefs(cfg, "tracing_on", "0\n");
    ok &= write_tracefs(cfg, "tracing_cpumask", cpu_mask_hex(cfg));
    ok &= write_tracefs(cfg, "buffer_size_kb", (std::to_string(cfg.buffer_kb) + "\n"));
    ok &= write_tracefs(cfg, "current_tracer", (cfg.tracer + "\n"));
    return ok;
}

/// Enable function tracing within latency tracers for more detail
auto set_trace_options(TraceConfig const& cfg) -> void
{
    std::string const trace_options = tracefs_path(cfg, "trace_options");
    (void)detail::write_text(trace_options.c_str(), "funcgraph-tail\n");  // Show function graph tails
    (void)detail::write_text(trace_options.c_str(), "funcgraph-proc\n");  // Show process names
    (void)detail::write_text(trace_options.c_str(), "latency-format\n");  // Use latency format
}

/// Clear what an earlier run left: the trace buffer, the max latency
/// counter and the snapshot.
/// \return false if the trace buffer could not be cleared.
auto clear_trace(TraceConfig const& cfg) -> bool
{
    // clear trace buffer
    bool const ok = write_tracefs(cfg, "trace", "\n");

    // Reset max latency counter (critical for wakeup_rt tracer)
    // Without this, the tracer only updates when it sees a NEW max latency
    (void)write_tracefs(cfg, "tracing_max_latency", "0\n");

    // clear snapshot if supported
    std::string const snap_clear = tracefs_path(cfg, "snapshot_clear");
    if (detail::file_exists(snap_clear.c_str())) {
        (void)detail::write_text(snap_clear.c_str(), "1\n");
    }
    return ok;
}

/// baseline proc snapshots
auto save_baseline_proc_state(TraceConfig const& cfg) -> void
{
    detail::save_file("/proc/interrupts", cfg.out_dir + "/rt_interrupts_baseline.txt");
    detail::save_file("/proc/softirqs", cfg.out_dir + "/rt_softirqs_baseline.txt");
}

/// Configure the tracer, clear what an earlier run left, save the baseline
/// proc snapshots, and then turn tracing on.
/// \return false if a write that tracing depends on failed.
auto begin_tracing(TraceConfig const& cfg) -> bool
{
    bool ok = configure_tracer(cfg);
    set_trace_options(cfg);
    ok &= clear_trace(cfg);
    save_baseline_proc_state(cfg);
    ok &= write_tracefs(cfg, "tracing_on", "1\n");
    return ok;
}

/// Print the tracer setup that was asked for.
auto print_setup(std::FILE* f, TraceConfig const& cfg) -> void
{
    std::println(f, "TraceController setup:");
    std::println(f, "  active_tracer: {} (always use wake tracer for low overhead)", cfg.tracer);
    std::println(f, "  duration_threshold_ns: {}", cfg.tripwire_duration_threshold_ns);
    std::println(f, "  cpu: {} (mask: {:#x})", cfg.cpu, cpu_mask(cfg));
    std::println(f, "  buffer_kb: {}", cfg.buffer_kb);
    std::println(f, "  tracefs: {}", cfg.tr_root);
}

/// Print how the setup went.
auto print_setup_outcome(std::FILE* f, bool snapshot_supported, bool ok) -> void
{
    std::println(f, "  snapshot_supported: {}", snapshot_supported ? "yes" : "no");
    std::println(f, "  configuration: {}", ok ? "SUCCESS" : "FAILED");
    std::println(f, "");
}

/// Read back current tracer to verify
auto print_current_tracer(std::FILE* f, TraceConfig const& cfg) -> void
{
    std::string current_tracer;
    if (detail::read_all(tracefs_path(cfg, "current_tracer").c_str(), current_tracer)) {
        std::print(f, "Current tracer: {}", current_tracer);
    } else {
        std::println(f, "ERROR: Cannot read current_tracer (permission denied?)");
    }
}

/// Log diagnostic information to help debug trace capture issues
auto write_setup_log(TraceConfig const& cfg, bool snapshot_supported, bool ok) -> void
{
    if (auto* f = std::fopen((cfg.out_dir + "/rt_trace_setup.log").c_str(), "w"); f) {
        print_setup(f, cfg);
        print_setup_outcome(f, snapshot_supported, ok);
        print_current_tracer(f, cfg);
        std::fclose(f);
    }
}

/// Log the reason of an event that left no trace because tracing is
/// disabled.
auto log_untraced_event(TraceConfig const& cfg, std::string const& reason) -> void
{
    if (auto* f = std::fopen((cfg.out_dir + "/rt_late.log").c_str(), "a"); f) {
        std::println(f, "{} (tracing disabled - no trace captured)", reason);
        std::fclose(f);
    }
}

/// Write marker so you can find the event in the trace, then stop tracing
/// to freeze buffers.
auto freeze_trace(TraceConfig const& cfg, std::string const& reason) -> void
{
    (void)write_tracefs(cfg, "trace_marker", reason + "\n");
    (void)write_tracefs(cfg, "tracing_on", "0\n");
}

/// Copy a tracefs file to an output file, when it can be read and is not
/// empty, and record the output file in the result.
auto save_trace_text(std::string const& source, std::string const& output_path, TraceController::CaptureResult& result) -> void
{
    std::string data;
    if (detail::read_all(source.c_str(), data) && (!data.empty())) {
        int const fd = ::open(output_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) {
            (void)detail::write_all(fd, data);
            ::close(fd);
            result.success = true;
            result.output_file = output_path;
        }
    }
}

/// Trigger snapshot if supported; otherwise dump current trace buffer
auto save_trace(TraceConfig const& cfg, bool snapshot_supported) -> TraceController::CaptureResult
{
    TraceController::CaptureResult result;
    std::string const snapshot = tracefs_path(cfg, "snapshot");
    if (snapshot_supported && detail::file_exists(snapshot.c_str())) {
        // Many kernels snapshot on write "1"
        (void)detail::write_text(snapshot.c_str(), "1\n");

        // Try to save snapshot - check if it worked
        save_trace_text(snapshot, cfg.out_dir + "/rt_snapshot.txt", result);
    }
    if (!result.success) {
        // Fallback to trace buffer
        save_trace_text(tracefs_path(cfg, "trace"), cfg.out_dir + "/rt_trace.txt", result);
    }
    return result;
}

/// dump proc state at event
auto save_proc_state_at_event(TraceConfig const& cfg) -> void
{
    detail::save_file("/proc/interrupts", cfg.out_dir + "/rt_interrupts_at_event.txt");
    detail::save_file("/proc/softirqs", cfg.out_dir + "/rt_softirqs_at_event.txt");
}

/// Log capture results
auto log_capture(TraceConfig const& cfg, std::string const& reason, TraceController::CaptureResult const& result) -> void
{
    if (auto* f = std::fopen((cfg.out_dir + "/rt_late.log").c_str(), "a"); f) {
        std::println(f, "{}", reason);
        if (result.success) {
            std::println(f, "  -> Trace captured successfully: {}", result.output_file);
        } else {
            std::println(f, "  -> WARNING: Failed to capture trace (check permissions and tracer status)");
        }
        std::fclose(f);
    }
}

}  // namespace

auto TraceController::start() -> bool
{
    // If tracing is disabled, explicitly disable any existing ftrace tracer
    // to ensure zero overhead, then mark as started
    if (!cfg_.enable_tracing) {
        switch_tracing_off(cfg_);
        started_ = true;
        tracing_enabled_ = false;
        return true;
    }

    tracing_enabled_ = true;
    started_ = begin_tracing(cfg_);
    snapshot_supported_ = detail::file_exists(tracefs_path(cfg_, "snapshot").c_str());
    write_setup_log(cfg_, snapshot_supported_, started_);
    return started_;
}

auto TraceController::capture(std::string const& reason) const -> CaptureResult
{
    // If tracing is disabled, just log the reason
    if (!tracing_enabled_) {
        log_untraced_event(cfg_, reason);
        CaptureResult result;
        result.tracing_disabled = true;
        return result;
    }

    freeze_trace(cfg_, reason);
    CaptureResult result = save_trace(cfg_, snapshot_supported_);
    save_proc_state_at_event(cfg_);
    log_capture(cfg_, reason, result);
    return result;
}

}  // namespace statusbar::realtime
