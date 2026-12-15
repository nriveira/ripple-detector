#ifndef __RIPPLE_ACC_AXES_H
#define __RIPPLE_ACC_AXES_H

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

/**
    Picks the accelerometer axes from an IMU stream's channel names: the first x/y/z group
    (<prefix>_X, <prefix>_Y, <prefix>_Z) whose prefix contains "ACC" (any case), e.g. ACC_X/Y/Z or
    IMU_A_ACC_X/Y/Z. Gyroscope or magnetometer groups (GYR_*, MAG_*) are skipped. Returns the three
    names in X, Y, Z order, or nothing if the stream has no such group.
*/
inline std::vector<std::string> findAccAxes (const std::vector<std::string>& channels)
{
    auto has = [&channels] (const std::string& name)
    { return std::find (channels.begin(), channels.end(), name) != channels.end(); };

    for (const auto& name : channels)
    {
        if (name.size() < 3 || name.compare (name.size() - 2, 2, "_X") != 0)
            continue;

        const std::string prefix = name.substr (0, name.size() - 2);
        std::string upper = prefix;
        std::transform (upper.begin(), upper.end(), upper.begin(), [] (unsigned char c) { return (char) std::toupper (c); });
        if (upper.find ("ACC") == std::string::npos)
            continue;

        if (has (prefix + "_Y") && has (prefix + "_Z"))
            return { prefix + "_X", prefix + "_Y", prefix + "_Z" };
    }
    return {};
}

#endif
