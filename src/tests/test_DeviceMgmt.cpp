// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 NVIDIA CORPORATION & AFFILIATES

#include "DeviceMgmt.hpp"
#include "Utils.hpp"

#include <boost/container/flat_map.hpp>

#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace
{

struct FakeSensor
{
    bool active;

    bool isActive() const
    {
        return active;
    }
};

using SensorMap =
    boost::container::flat_map<std::string, std::shared_ptr<FakeSensor>>;

std::shared_ptr<FakeSensor> makeSensor(bool active)
{
    return std::make_shared<FakeSensor>(FakeSensor{active});
}

} // namespace

TEST(FindActiveSensor, ActiveNameSensorIsFound)
{
    auto sensor = makeSensor(true);
    SensorMap sensors{{"Board_Temp", sensor}};
    SensorBaseConfigMap cfg{{"Name", std::string("Board_Temp")}};

    EXPECT_EQ(findActiveSensor(sensors, cfg), sensor);
}

// Name is a placeholder whose channel Labels exclude, so its entry stays null
// and the device is used by the Name1 sensor only.
TEST(FindActiveSensor, PlaceholderNameFindsName1Sensor)
{
    auto sensor = makeSensor(true);
    SensorMap sensors{{"Local_Unused", nullptr}, {"Remote_Temp", sensor}};
    SensorBaseConfigMap cfg{{"Name", std::string("Local_Unused")},
                            {"Name1", std::string("Remote_Temp")}};

    EXPECT_EQ(findActiveSensor(sensors, cfg), sensor);
}

TEST(FindActiveSensor, NoActiveSensorIsNull)
{
    SensorMap sensors{{"Local_Unused", nullptr},
                      {"Remote_Temp", makeSensor(false)}};
    SensorBaseConfigMap cfg{{"Name", std::string("Local_Unused")},
                            {"Name1", std::string("Remote_Temp")}};

    EXPECT_EQ(findActiveSensor(sensors, cfg), nullptr);
}

// Only the first sensor matching Name is checked, so an inactive Temp_1 does
// not fall through to the active sensor of another device, Temp_10.
TEST(FindActiveSensor, InactiveNameDoesNotMatchAnotherDevice)
{
    SensorMap sensors{{"Temp_1", makeSensor(false)},
                      {"Temp_10", makeSensor(true)}};
    SensorBaseConfigMap cfg{{"Name", std::string("Temp_1")}};

    EXPECT_EQ(findActiveSensor(sensors, cfg), nullptr);
}

TEST(FindActiveSensor, Name1MatchesExactly)
{
    SensorMap sensors{{"Board_Temp_1", nullptr},
                      {"Die_Temp_10", makeSensor(true)}};
    SensorBaseConfigMap cfg{{"Name", std::string("Board_Temp_1")},
                            {"Name1", std::string("Die_Temp_1")}};

    EXPECT_EQ(findActiveSensor(sensors, cfg), nullptr);
}

TEST(FindActiveSensor, Name1IgnoresSpaceUnderscoreDifference)
{
    auto sensor = makeSensor(true);
    SensorMap sensors{{"Local_Unused", nullptr}, {"Remote_Temp", sensor}};
    SensorBaseConfigMap cfg{{"Name", std::string("Local_Unused")},
                            {"Name1", std::string("Remote Temp")}};

    EXPECT_EQ(findActiveSensor(sensors, cfg), sensor);
}
