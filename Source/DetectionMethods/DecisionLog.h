#ifndef __RIPPLE_DECISION_LOG_H
#define __RIPPLE_DECISION_LOG_H

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

/**
    One line per candidate ripple onset (every onset the method found after calibration), with the values
    each veto looked at and what was decided, so rejected events can be audited against the recording.

    The audio thread appends to a vector reserved in advance (no allocation while running; records past
    the capacity are counted, not stored). The message thread writes the CSV after acquisition stops.
*/
class DecisionLog
{
public:
    enum Veto : uint8_t
    {
        NONE = 0,
        NOISE = 1, // the noise channel was above Noise Std Dev at the onset sample
        MOVEMENT = 2, // movement detection was blocking (ACC m/s2: the 0.5 s mean was at or above the threshold)
    };

    struct Record
    {
        int64_t sampleNumber; // the onset, on this stream's clock
        double rippleZ; // the method's feature at the onset, in baseline SDs
        double noiseZ; // the noise channel's feature there, in its baseline SDs (NaN: no noise channel)
        double accMean; // mean dynamic acceleration over the window before the onset, m/s^2 (NaN: not ACC m/s2)
        uint8_t vetoes; // Veto bits
        bool fired; // the ripple TTL went high
        bool stimSent; // a laser trigger or Stim. Output pulse went out (not dropped in Stim. Lockout)
    };

    void prepare (size_t capacity)
    {
        records.clear();
        records.reserve (capacity);
        dropped = 0;
    }

    void clear()
    {
        records.clear();
        dropped = 0;
    }

    /** Audio thread */
    void add (const Record& r)
    {
        if (records.size() < records.capacity())
            records.push_back (r);
        else
            dropped++;
    }

    const std::vector<Record>& getRecords() const { return records; }
    uint32_t getDropped() const { return dropped; }

    static std::string vetoName (uint8_t v)
    {
        if (v == (NOISE | MOVEMENT))
            return "noise+movement";
        if (v == NOISE)
            return "noise";
        if (v == MOVEMENT)
            return "movement";
        return "";
    }

    static constexpr double missing() { return std::numeric_limits<double>::quiet_NaN(); }

    /** Writes the records as CSV; returns false if the file could not be opened */
    bool writeCsv (const std::string& path, double sampleRate, const std::string& header = "") const
    {
        FILE* f = std::fopen (path.c_str(), "w");
        if (f == nullptr)
            return false;

        if (! header.empty())
            std::fprintf (f, "%s", header.c_str());
        std::fprintf (f, "sample_number,time_s,decision,veto,ripple_z,noise_z,acc_mean_ms2,stim_sent\n");

        auto num = [] (double v)
        { return std::isnan (v) ? std::string() : std::to_string (v); };

        for (const auto& r : records)
        {
            const std::string decision = r.fired ? "fired" : "vetoed";
            std::fprintf (f, "%lld,%.6f,%s,%s,%s,%s,%s,%d\n", (long long) r.sampleNumber, sampleRate > 0.0 ? (double) r.sampleNumber / sampleRate : 0.0, decision.c_str(), vetoName (r.vetoes).c_str(), num (r.rippleZ).c_str(), num (r.noiseZ).c_str(), num (r.accMean).c_str(), r.stimSent ? 1 : 0);
        }
        std::fclose (f);
        return true;
    }

private:
    std::vector<Record> records;
    std::atomic<uint32_t> dropped { 0 };
};

#endif
