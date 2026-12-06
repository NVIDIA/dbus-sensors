#include "Gpio.hpp"

#include "Error.hpp"

#include <gpiod.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/async.hpp>

#include <bitset>
#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

PHOSPHOR_LOG2_USING;

namespace nvidia::write_protect
{

auto Gpio::acquire() -> bool
{
    gpiod::line tempLine;
    try
    {
        tempLine = gpiod::find_line(config.lineName);
    }
    catch (const std::exception& e)
    {
        warning("Error searching for GPIO line {LINE}: {ERROR}", "LINE",
                config.lineName, "ERROR", e.what());
        return false;
    }

    if (!tempLine)
    {
        return false;
    }

    info("Found GPIO line {LINE}", "LINE", config.lineName);

    std::bitset<32> flags =
        config.activeLow ? gpiod::line_request::FLAG_ACTIVE_LOW : 0;

    if (config.pollInterval)
    {
        // poll mode
        try
        {
            tempLine.request(
                {config.lineName, gpiod::line_request::DIRECTION_INPUT, flags});
        }
        catch (std::exception& e)
        {
            warning("Failed requesting line for {GPIO}: {ERROR}", "GPIO",
                    config.lineName, "ERROR", e.what());
            return false;
        }

        info("GPIO {LINE} using poll mode ({MS}ms)", "LINE", config.lineName,
             "MS", config.pollInterval->count());
        line = std::move(tempLine);
        return true;
    }

    // fdio mode
    try
    {
        tempLine.request(
            {config.lineName, gpiod::line_request::EVENT_BOTH_EDGES, flags});
    }
    catch (std::exception& e)
    {
        warning("Failed requesting line for {GPIO}: {ERROR}", "GPIO",
                config.lineName, "ERROR", e.what());
        return false;
    }

    line = std::move(tempLine);
    return true;
}

void Gpio::teardown()
{
    if (line)
    {
        if (line.is_requested())
        {
            line.release();
        }
        line.reset();
    }
}

auto Gpio::create(sdbusplus::async::context& ctx, const GpioConfig& config)
    -> sdbusplus::async::task<std::optional<Gpio>>
{
    // Two suppressions apply to every get_stop_token() below: stdexec is
    // only reachable through <sdbusplus/async.hpp>, and the analyzer wrongly
    // believes the task context is uninitialized (see STDEXEC_ASSERT).
    // NOLINTNEXTLINE(misc-include-cleaner,clang-analyzer-core.uninitialized.Branch)
    auto token = co_await stdexec::get_stop_token();
    auto gpio = Gpio(ctx, config);

    while (!token.stop_requested())
    {
        if (gpio.acquire())
        {
            co_return gpio;
        }
        co_await sdbusplus::async::sleep_for(ctx, acquireLineRetryInterval);
    }

    co_return {};
}

auto Gpio::set([[maybe_unused]] bool value)
    -> sdbusplus::async::task<Result<void>>
{
    co_return std::unexpected(Error::Unsupported);
}

auto Gpio::get() -> sdbusplus::async::task<Result<bool>>
{
    // NOLINTNEXTLINE(misc-include-cleaner,clang-analyzer-core.uninitialized.Branch)
    auto token = co_await stdexec::get_stop_token();
    while (!token.stop_requested())
    {
        std::error_code ec;
        try
        {
            const bool value = line.get_value() != 0;
            lastValue = value;
            co_return value;
        }
        catch (const std::system_error& e)
        {
            ec = e.code();
        }

        if (ec != std::errc::no_such_device &&
            ec != std::errc::bad_file_descriptor)
        {
            co_return std::unexpected(Error::Io);
        }

        warning("GPIO chip for line {LINE} was removed - trying to reacquire",
                "LINE", config.lineName);

        // GPIO chip was removed, try to acquire it then retry reading the GPIO
        teardown();
        while (!token.stop_requested())
        {
            if (acquire())
            {
                break;
            }
            co_await sdbusplus::async::sleep_for(*ctx,
                                                 acquireLineRetryInterval);
        }
    }

    // Aborted if we never called teardown()
    auto error = line ? Error::Aborted : Error::Unavailable;
    co_return std::unexpected(error);
}

void Gpio::drainEvents()
{
    try
    {
        for (size_t i = 0; i < maxDrainedEvents &&
                           line.event_wait(std::chrono::nanoseconds(0));
             ++i)
        {
            line.event_read();
        }
    }
    catch (const std::system_error& e)
    {
        // libgpiod reports I/O failures (e.g. ENODEV once the chip is gone)
        // as std::system_error.  The caller re-reads the line next, which
        // handles them.
        debug("Failed draining events on GPIO line {LINE}: {ERROR}", "LINE",
              config.lineName, "ERROR", e.what());
    }
}

auto Gpio::changed() -> sdbusplus::async::task<Result<bool>>
{
    if (!config.pollInterval)
    {
        // Edge mode: wait for a line event sent by the kernel.
        //
        // The fd is level-triggered in the event loop and fdio ignores
        // wake-ups while nobody is awaiting it, so a watcher left registered
        // with an unread event busy-spins the loop.  Register the fd only
        // for the duration of the wait; edges arriving while the caller is
        // not in changed() stay queued in the kernel and complete the next
        // wait immediately.
        //
        // The watcher must be gone before get() runs: its recovery path
        // releases the line, which closes the fd.
        // NOLINTNEXTLINE(misc-include-cleaner,clang-analyzer-core.uninitialized.Branch)
        auto token = co_await stdexec::get_stop_token();

        // Copy the last read value since Gpio::get() updates it for
        // successful reads.
        std::optional<bool> cur = lastValue;

        while (!token.stop_requested())
        {
            bool watching = true;
            try
            {
                sdbusplus::async::fdio watcher(*ctx, line.event_get_fd());
                co_await watcher.next();
            }
            catch (const std::runtime_error& e)
            {
                // Expected failures only: libgpiod throws std::system_error
                // when the event fd is unavailable and fdio throws
                // std::runtime_error when it cannot register the fd.
                // Anything else is a bug and must propagate.
                warning("Failed waiting for edge on GPIO line {LINE}: {ERROR}",
                        "LINE", config.lineName, "ERROR", e.what());
                watching = false;
            }

            if (!watching)
            {
                // No edge events available: degrade to a slow re-read of
                // the line rather than losing the source.
                co_await sdbusplus::async::sleep_for(*ctx,
                                                     acquireLineRetryInterval);
            }

            // Discard every queued event so a burst of edges is handled
            // once.  If the chip was removed the wake-up was POLLERR and
            // reading throws; get()'s recovery loop will teardown/reacquire
            // the line.
            drainEvents();

            // An edge does not imply a new level (a glitch returns to where
            // it started), so only report errors and real changes.
            Result<bool> value = co_await get();
            if (!value || !cur || *cur != *value)
            {
                co_return value;
            }
        }

        co_return std::unexpected(Error::Aborted);
    }

    // Poll mode: sleep and re-read until the value differs from current.
    const std::chrono::milliseconds pollInterval = *config.pollInterval;
    // NOLINTNEXTLINE(misc-include-cleaner,clang-analyzer-core.uninitialized.Branch)
    auto token = co_await stdexec::get_stop_token();

    // Deadline for successfully reading the GPIO line once
    auto deadline = std::chrono::steady_clock::now() + pollGpioChangedTimeout;

    // Copy the last read value since Gpio::get() updates it for
    // successful reads.
    std::optional<bool> cur = lastValue;

    while (!token.stop_requested())
    {
        Result<bool> value = co_await get();
        if (value)
        {
            // Return the read value if there's no previously recorded value or
            // the value changed.
            if (!cur || *cur != *value)
            {
                co_return value;
            }

            // Refresh the deadline
            deadline = std::chrono::steady_clock::now() +
                       pollGpioChangedTimeout;
        }
        else
        {
            if (value.error() == Error::Unavailable)
            {
                co_return std::unexpected(Error::Unavailable);
            }

            auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
            {
                co_return std::unexpected(Error::Timeout);
            }
        }

        co_await sdbusplus::async::sleep_for(*ctx, pollInterval);
    }

    co_return std::unexpected(Error::Aborted);
}

} // namespace nvidia::write_protect
