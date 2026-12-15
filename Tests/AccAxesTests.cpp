/*
    Standalone tests for picking an IMU stream's accelerometer axes (Source/AccAxes.h).
*/

#include "AccAxes.h"

#include <cstdio>
#include <string>
#include <vector>

namespace
{
int failures = 0;
int checks = 0;

void check (bool condition, const std::string& message)
{
    checks++;
    if (! condition)
    {
        failures++;
        std::printf ("  FAIL: %s\n", message.c_str());
    }
}

using Names = std::vector<std::string>;

void testAccAxes()
{
    std::printf ("ACC axes\n");

    check (findAccAxes ({ "GYR_X", "GYR_Y", "GYR_Z", "ACC_Z", "ACC_X", "ACC_Y" }) == Names ({ "ACC_X", "ACC_Y", "ACC_Z" }),
           "GLANCE IMU: ACC_X/Y/Z in X, Y, Z order, gyroscope skipped");

    check (findAccAxes ({ "IMU_A_GYR_X", "IMU_A_GYR_Y", "IMU_A_GYR_Z", "IMU_A_ACC_X", "IMU_A_ACC_Y", "IMU_A_ACC_Z", "IMU_B_ACC_X",
                          "IMU_B_ACC_Y", "IMU_B_ACC_Z" })
               == Names ({ "IMU_A_ACC_X", "IMU_A_ACC_Y", "IMU_A_ACC_Z" }),
           "two IMUs: the first ACC group");

    check (findAccAxes ({ "acc_X", "acc_Y", "acc_Z" }) == Names ({ "acc_X", "acc_Y", "acc_Z" }), "prefix in any case");

    check (findAccAxes ({ "ACC_X", "ACC_Y" }).empty(), "incomplete group: nothing");
    check (findAccAxes ({ "CH1", "CH2", "AUX1", "AUX2", "AUX3" }).empty(), "no ACC group: nothing");
    check (findAccAxes ({}).empty(), "no channels: nothing");
    check (findAccAxes ({ "_X", "_Y", "_Z" }).empty(), "no prefix: nothing");
}
} // namespace

int main()
{
    testAccAxes();

    std::printf ("\n%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
