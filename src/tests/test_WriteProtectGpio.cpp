// Unit tests for the GPIO protector (nvidia-fw-write-protect/Protectors).
//
// The real Gpio class runs on a real sdbusplus async context, so the event
// fd goes through sd-event and sdbusplus::async::fdio exactly as it does in
// the daemon.  Only libgpiod is replaced, by write-protect-stubs/gpiod.hpp.

#include "Protectors/Gpio.hpp"

#include <sys/socket.h>
#include <systemd/sd-bus-protocol.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-id128.h>

#include <gpiod.hpp>
#include <sdbusplus/async.hpp>
#include <sdbusplus/bus.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>

#include <gtest/gtest.h>

namespace nvidia::write_protect
{
namespace
{

using namespace std::chrono_literals;
using sdbusplus::async::sleep_for;
using sdbusplus::async::task;
using Clock = std::chrono::steady_clock;

/**
 * @brief Answer the org.freedesktop.DBus.Hello call a bus client sends.
 *
 * sdbusplus::bus_t requires its bus to have a unique name, which a bus only
 * gets from the reply to Hello.
 */
int replyToHello(sd_bus_message* m, void* /*userdata*/, sd_bus_error* /*error*/)
{
    if (sd_bus_message_is_method_call(m, "org.freedesktop.DBus", "Hello") <= 0)
    {
        return 0;
    }

    sd_bus_message* reply = nullptr;
    int rc = sd_bus_message_new_method_return(m, &reply);
    if (rc >= 0)
    {
        rc = sd_bus_message_append_basic(reply, 's', ":1.1");
    }
    if (rc >= 0)
    {
        rc = sd_bus_send(nullptr, reply, nullptr);
    }
    sd_bus_message_unref(reply);
    return rc < 0 ? rc : 1;
}

/**
 * @brief Create a connected sd-bus without a D-Bus broker.
 *
 * sdbusplus::async::context needs a connected bus, and the unit-test
 * environment has no broker.  Connect two sd-bus objects to each other over
 * a socketpair, with @p peer playing the broker's part just far enough for
 * @p bus to finish connecting.  The tests only use @p bus as the context's
 * bus; @p peer keeps the connection open.
 */
void makeConnectedBus(sd_bus*& bus, sd_bus*& peer)
{
    std::array<int, 2> fds{};
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds.data()),
              0);

    sd_id128_t id;
    ASSERT_GE(sd_id128_randomize(&id), 0);

    ASSERT_GE(sd_bus_new(&peer), 0);
    ASSERT_GE(sd_bus_set_fd(peer, fds[0], fds[0]), 0);
    ASSERT_GE(sd_bus_set_server(peer, 1, id), 0);
    ASSERT_GE(sd_bus_set_anonymous(peer, 1), 0);
    ASSERT_GE(sd_bus_add_filter(peer, nullptr, replyToHello, nullptr), 0);
    ASSERT_GE(sd_bus_start(peer), 0);

    ASSERT_GE(sd_bus_new(&bus), 0);
    ASSERT_GE(sd_bus_set_fd(bus, fds[1], fds[1]), 0);
    ASSERT_GE(sd_bus_set_anonymous(bus, 1), 0);
    ASSERT_GE(sd_bus_set_bus_client(bus, 1), 0);
    ASSERT_GE(sd_bus_start(bus), 0);

    auto deadline = Clock::now() + 5s;
    while (sd_bus_is_ready(bus) <= 0)
    {
        ASSERT_LT(Clock::now(), deadline) << "sd-bus handshake did not finish";
        ASSERT_GE(sd_bus_process(bus, nullptr), 0);
        ASSERT_GE(sd_bus_process(peer, nullptr), 0);
    }
}

gpiod::testing::FakeLine& fake()
{
    return gpiod::testing::fakeLine();
}

// Members are public because test bodies are capture-less coroutine lambdas
// that take the fixture by reference.
class GpioTest : public ::testing::Test
{
  public:
    void SetUp() override
    {
        fake().reset();
        ASSERT_NO_FATAL_FAILURE(makeConnectedBus(bus, peer));
        ctx =
            std::make_unique<sdbusplus::async::context>(sdbusplus::bus_t(bus));
    }

    void TearDown() override
    {
        ctx.reset();
        sd_bus_flush_close_unref(peer);
        sd_bus_flush_close_unref(bus);
        fake().reset();
    }

    /**
     * @brief Run @p body on the context until it finishes.
     *
     * An exception escaping @p body is rethrown from here.
     */
    void run(std::function<task<>(GpioTest&)> body)
    {
        std::exception_ptr error;
        ctx->spawn([](GpioTest& self, std::function<task<>(GpioTest&)> body,
                      std::exception_ptr& error) -> task<> {
            try
            {
                co_await body(self);
            }
            catch (...)
            {
                error = std::current_exception();
            }
            self.ctx->request_stop();
        }(*this, std::move(body), error));
        ctx->run();
        if (error)
        {
            std::rethrow_exception(error);
        }
    }

    /** @brief Run @p action on the context after @p delay. */
    void after(std::chrono::milliseconds delay,
               std::function<void()> action) const
    {
        ctx->spawn(
            [](sdbusplus::async::context& ctx, std::chrono::milliseconds delay,
               std::function<void()> action) -> task<> {
                co_await sleep_for(ctx, delay);
                action();
            }(*ctx, delay, std::move(action)));
    }

    /** @brief Create an edge-mode Gpio. */
    auto create() const -> task<Gpio>
    {
        auto gpio =
            co_await Gpio::create(*ctx, GpioConfig{"WP_TEST", false, {}});
        if (!gpio)
        {
            throw std::runtime_error("Gpio::create() returned no object");
        }
        co_return std::move(*gpio);
    }

    sd_bus* bus = nullptr;
    sd_bus* peer = nullptr;
    std::unique_ptr<sdbusplus::async::context> ctx;
};

TEST_F(GpioTest, EdgesLeavingLevelUnchangedAreNotReported)
{
    run([](GpioTest& self) -> task<> {
        auto gpio = co_await self.create();
        co_await gpio.get();

        // A glitch (low -> high -> low), then a real change.
        fake().edge();
        fake().edge();
        self.after(100ms, [] { fake().edge(); });

        EXPECT_EQ(co_await gpio.changed(), true);
        EXPECT_EQ(fake().eventsRead, 3);
    });
}

TEST_F(GpioTest, BurstOfEdgesIsDrainedAndReportedOnce)
{
    run([](GpioTest& self) -> task<> {
        auto gpio = co_await self.create();
        co_await gpio.get();

        // Five edges queued before anybody waits; the line ends up high.
        for (int i = 0; i < 5; i++)
        {
            fake().edge();
        }

        EXPECT_EQ(co_await gpio.changed(), true);
        EXPECT_EQ(fake().eventsRead, 5);

        // Nothing is left over: the next changed() waits for a new edge.
        self.after(100ms, [] { fake().edge(); });

        auto start = Clock::now();
        EXPECT_EQ(co_await gpio.changed(), false);
        EXPECT_GE(Clock::now() - start, 100ms);
    });
}

TEST_F(GpioTest, DrainIsBoundedOnChatteringLine)
{
    run([](GpioTest& self) -> task<> {
        auto gpio = co_await self.create();
        co_await gpio.get();

        // More queued events than one changed() call may discard, ending at
        // a new level.
        constexpr int edges = 101;
        for (int i = 0; i < edges; i++)
        {
            fake().edge();
        }

        EXPECT_EQ(co_await gpio.changed(), true);
        EXPECT_LT(fake().eventsRead, edges);
    });
}

// Regression test for the event-loop busy-spin: an edge that arrives while
// the caller is not in changed() (DomainManager sleeps for a cool-off between
// calls) must not keep the event loop running.
TEST_F(GpioTest, EdgeQueuedBetweenCallsDoesNotSpinEventLoop)
{
    run([](GpioTest& self) -> task<> {
        auto gpio = co_await self.create();
        co_await gpio.get();

        fake().edge();
        EXPECT_EQ(co_await gpio.changed(), true);

        // Queue an edge, then stay out of changed() for 400 ms.  A spinning
        // loop burns the whole window; an idle one uses almost nothing.
        // Process CPU time is used because the event loop runs on the
        // context's worker thread.
        fake().edge();
        auto cpuBefore = std::clock();
        co_await sleep_for(*self.ctx, 400ms);
        EXPECT_LT(std::clock() - cpuBefore, CLOCKS_PER_SEC / 10);

        // The queued edge was not lost.
        EXPECT_EQ(co_await gpio.changed(), false);
    });
}

TEST_F(GpioTest, ChipRemovalReacquiresLine)
{
    run([](GpioTest& self) -> task<> {
        auto gpio = co_await self.create();
        co_await gpio.get();

        // The chip goes away and comes back with the line high.
        self.after(20ms, [] {
            fake().level = true;
            fake().removeChip();
        });

        EXPECT_EQ(co_await gpio.changed(), true);
        EXPECT_EQ(fake().requests, 2);

        // Edge events work on the reacquired line.
        fake().edge();
        EXPECT_EQ(co_await gpio.changed(), false);
    });
}

// If the event fd cannot be obtained, the source must survive and fall back
// to re-reading the line at the retry interval (5 s).
TEST_F(GpioTest, EventFdFailureFallsBackToRereadingLine)
{
    run([](GpioTest& self) -> task<> {
        auto gpio = co_await self.create();
        co_await gpio.get();

        fake().eventFdErrno = EINVAL;
        fake().level = true;

        auto start = Clock::now();
        EXPECT_EQ(co_await gpio.changed(), true);
        EXPECT_GE(Clock::now() - start, 4500ms);
    });
}

// Only the expected failures are handled; a programming error must reach
// the caller so that the daemon exits and systemd restarts it.
TEST_F(GpioTest, UnexpectedExceptionPropagates)
{
    EXPECT_THROW(run([](GpioTest& self) -> task<> {
                     auto gpio = co_await self.create();
                     fake().eventFdLogicError = true;
                     co_await gpio.changed();
                 }),
                 std::logic_error);
}

} // namespace
} // namespace nvidia::write_protect
