#pragma once
#include <cstdint>
#include <cmath>

namespace ciq {
enum class RawQuality : uint8_t { valid=0, crc_error=1, read_error=2, conversion_error=3 };
enum RawFlags : uint8_t { configuration_changed=1, registry_rejected=2 };
// Values describe the actual read attempt, not the last good value.
// Identity and calibration are captured before conversion begins.
struct RawSample {
    uint64_t conversion_ms=0, read_ms=0;
    uint32_t sensor_revision=0, interval_ms=0;
    uint8_t rom[8]{};
    uint8_t role=0, flags=0;
    RawQuality quality=RawQuality::read_error;
    float raw_c=NAN, offset_c=0;
};
inline RawSample finish_raw(RawSample r,uint64_t conversion,uint64_t read,
                            bool converted,bool read_ok,bool crc_ok,float temp) {
    r.conversion_ms=conversion;r.read_ms=read;r.raw_c=NAN;
    if(!converted)r.quality=RawQuality::conversion_error;
    else if(!crc_ok)r.quality=RawQuality::crc_error;
    else if(!read_ok||!std::isfinite(temp)||temp < -55||temp > 125)r.quality=RawQuality::read_error;
    else {r.quality=RawQuality::valid;r.raw_c=temp;}
    return r;
}
}
