#pragma once

// Unit-test stand-in for the libgpiod 1.x C++ binding.
//
// It models one GPIO line.  The line's event fd is the read end of a pipe:
// every byte written is one queued edge event, so the fd stays readable
// until the event is read, like a kernel line-event fd.  Errors are reported
// the way bindings/cxx/line.cpp reports them: by throwing std::system_error.
//
// This directory is first on the test's include path, so this header is used
// in place of the real <gpiod.hpp> and the test does not link libgpiod.

#include <poll.h>
#include <unistd.h>

#include <array>
#include <bitset>
#include <cerrno>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace gpiod
{

namespace testing
{

/** @brief State of the fake line, shared by every gpiod::line handle. */
struct FakeLine
{
    int readFd = -1;
    int writeFd = -1;

    /** @brief Level returned by get_value(). */
    bool level = false;

    /** @brief get_value() throws this errno when non-zero. */
    int getValueErrno = 0;
    /** @brief event_get_fd() throws this errno when non-zero. */
    int eventFdErrno = 0;
    /** @brief event_get_fd() throws std::logic_error (a programming bug). */
    bool eventFdLogicError = false;

    int requests = 0;
    int eventsRead = 0;

    /** @brief Toggle the level and queue one edge event. */
    void edge()
    {
        level = !level;
        char c = 1;
        [[maybe_unused]] ssize_t written = ::write(writeFd, &c, 1);
    }

    /**
     * @brief Simulate removal of the GPIO chip.
     *
     * The event fd becomes permanently ready and reads from the line fail
     * with ENODEV until the line is requested again.
     */
    void removeChip()
    {
        closeFd(writeFd);
        getValueErrno = ENODEV;
    }

    void reset()
    {
        closeFd(readFd);
        closeFd(writeFd);
        *this = FakeLine{};
    }

    static void closeFd(int& fd)
    {
        if (fd >= 0)
        {
            ::close(fd);
            fd = -1;
        }
    }
};

inline FakeLine& fakeLine()
{
    static FakeLine line;
    return line;
}

} // namespace testing

// The names below are libgpiod's, not this repository's.
// NOLINTBEGIN(readability-identifier-naming)

struct line_request
{
    enum
    {
        DIRECTION_INPUT = 1,
        EVENT_BOTH_EDGES = 2,
    };
    static inline const std::bitset<32> FLAG_ACTIVE_LOW{1};

    std::string consumer;
    int request_type;
    std::bitset<32> flags;
};

struct line_event
{};

class line
{
    // Like the real binding, a line shares ownership of its chip, so the
    // class is not trivially copyable.
    std::shared_ptr<int> chip;
    bool requested = false;

    void throwIfNull() const
    {
        if (!chip)
        {
            throw std::logic_error("object not holding a GPIO line handle");
        }
    }

    [[noreturn]] static void fail(int error, const char* what)
    {
        throw std::system_error(error, std::system_category(), what);
    }

  public:
    line() = default;
    explicit line(std::shared_ptr<int> chip) : chip(std::move(chip)) {}

    explicit operator bool() const noexcept
    {
        return chip != nullptr;
    }

    void reset() noexcept
    {
        chip.reset();
        requested = false;
    }

    bool is_requested() const
    {
        throwIfNull();
        return requested;
    }

    void request(const line_request& /*config*/)
    {
        throwIfNull();
        auto& fake = testing::fakeLine();
        std::array<int, 2> fds{};
        if (::pipe(fds.data()) != 0)
        {
            fail(errno, "error requesting GPIO line");
        }
        testing::FakeLine::closeFd(fake.readFd);
        testing::FakeLine::closeFd(fake.writeFd);
        fake.readFd = fds[0];
        fake.writeFd = fds[1];
        fake.requests++;
        // The chip is back.
        fake.getValueErrno = 0;
        requested = true;
    }

    void release()
    {
        throwIfNull();
        auto& fake = testing::fakeLine();
        testing::FakeLine::closeFd(fake.readFd);
        testing::FakeLine::closeFd(fake.writeFd);
        requested = false;
    }

    int get_value() const
    {
        throwIfNull();
        const auto& fake = testing::fakeLine();
        if (fake.getValueErrno != 0)
        {
            fail(fake.getValueErrno, "error reading GPIO line value");
        }
        return fake.level ? 1 : 0;
    }

    int event_get_fd() const
    {
        throwIfNull();
        const auto& fake = testing::fakeLine();
        if (fake.eventFdLogicError)
        {
            throw std::logic_error("fake event_get_fd() programming error");
        }
        if (fake.eventFdErrno != 0)
        {
            fail(fake.eventFdErrno,
                 "unable to get the line event file descriptor");
        }
        return fake.readFd;
    }

    bool event_wait(const std::chrono::nanoseconds& timeout) const
    {
        throwIfNull();
        pollfd p{testing::fakeLine().readFd, POLLIN | POLLPRI, 0};
        auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(timeout);
        int rc = ::poll(&p, 1, static_cast<int>(ms.count()));
        if (rc < 0)
        {
            fail(errno, "error polling for events");
        }
        return rc > 0;
    }

    line_event event_read() const
    {
        throwIfNull();
        auto& fake = testing::fakeLine();
        char c = 0;
        ssize_t n = ::read(fake.readFd, &c, 1);
        if (n < 0)
        {
            fail(errno, "error reading line event");
        }
        if (n == 0)
        {
            fail(ENODEV, "error reading line event");
        }
        fake.eventsRead++;
        return {};
    }
};

inline line find_line(const std::string& /*name*/)
{
    return line(std::make_shared<int>(0));
}

// NOLINTEND(readability-identifier-naming)

} // namespace gpiod
