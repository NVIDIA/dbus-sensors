/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * openocd-launcher: ExecStart of openocdon.service. Picks the OpenOCD board
 * file from the FRU board names and the Entity Manager CPU count, then execs
 * openocd with it.
 */
#include "OpenOCDLauncher.hpp"

#include <unistd.h>

#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/exception.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace
{

constexpr auto openocdPath = "/usr/bin/openocd";
constexpr auto scriptsDir = "/usr/share/openocd/scripts";

sdbusplus::bus_t connect()
{
    try
    {
        return sdbusplus::bus::new_default();
    }
    catch (const sdbusplus::exception_t& e)
    {
        lg2::error("Not starting OpenOCD: cannot connect to D-Bus: {ERROR}",
                   "ERROR", e);
        throw;
    }
}

// Ask the owning services directly, not the object mapper, so a busy mapper
// cannot delay or empty the result.
openocd_launcher::ManagedObjects getManagedObjects(
    sdbusplus::bus_t& bus, const char* service, const char* path)
{
    try
    {
        auto call = bus.new_method_call(service, path,
                                        "org.freedesktop.DBus.ObjectManager",
                                        "GetManagedObjects");
        return bus.call(call).unpack<openocd_launcher::ManagedObjects>();
    }
    catch (const sdbusplus::exception_t& e)
    {
        lg2::error("Not starting OpenOCD: cannot read {SERVICE}: {ERROR}",
                   "SERVICE", service, "ERROR", e);
        throw;
    }
}

} // namespace

int main()
{
    std::vector<std::string> names;
    size_t numCpus = 0;
    try
    {
        auto bus = connect();
        names = openocd_launcher::productNames(
            getManagedObjects(bus, "xyz.openbmc_project.FruDevice", "/"));
        numCpus = openocd_launcher::cpuCount(
            getManagedObjects(bus, "xyz.openbmc_project.EntityManager",
                              "/xyz/openbmc_project/inventory"));
    }
    catch (const sdbusplus::exception_t&)
    {
        return EXIT_FAILURE;
    }

    auto board = openocd_launcher::selectBoard(
        names, numCpus,
        openocd_launcher::boardFiles(
            std::filesystem::path(scriptsDir) / "board"));
    if (!board)
    {
        lg2::error("Not starting OpenOCD: {ERROR}", "ERROR", board.error());
        return EXIT_FAILURE;
    }

    std::vector<std::string> args = {
        "openocd", "--search",       scriptsDir, "-f", "interface/cswp.cfg",
        "-f",      "board/" + *board};
    std::vector<char*> argv(args.size() + 1, nullptr);
    std::ranges::transform(args, argv.begin(), [](std::string& arg) {
        return arg.data();
    });

    lg2::info("Starting OpenOCD with {BOARD} for {CPUS} CPUs", "BOARD",
              args.back(), "CPUS", numCpus);
    execv(openocdPath, argv.data());
    lg2::error("Failed to exec {PATH}: {ERROR}", "PATH", openocdPath, "ERROR",
               std::strerror(errno));
    return EXIT_FAILURE;
}
