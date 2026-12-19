#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
namespace drive::netplay {
inline constexpr size_t kPacketBytes=52;
inline constexpr uint16_t kProtocolVersion=1;
struct VehicleState { uint64_t session=0; uint32_t peer=0,sequence=0,car_key=0; float x=0,y=0,z=0,heading=0,speed_mps=0; };
bool encode(const VehicleState&,std::array<uint8_t,kPacketBytes>&);
bool decode(const uint8_t*,size_t,VehicleState&);

// Fixed-capacity receive-time buffer for smooth remote-car rendering. Push only
// validated states from one peer; sample at now - interpolation_delay_us.
class VehicleStateBuffer {
 public:
  static constexpr size_t kCapacity = 32;
  bool push(const VehicleState& state, uint64_t received_at_us);
  bool sample(uint64_t target_time_us, VehicleState& state) const;
  // Like sample(), but dead-reckons past the newest sample using the last
  // two samples' velocity, capped at max_extrapolate_us (packet-loss cover).
  bool sample_extrapolated(uint64_t target_time_us, VehicleState& state,
                           uint64_t max_extrapolate_us = 250000) const;
  bool fresh(uint64_t now_us, uint64_t timeout_us = 1000000) const;
  void clear();
  size_t size() const { return size_; }

 private:
  struct Sample {
    VehicleState state{};
    uint64_t received_at_us = 0;
  };
  std::array<Sample, kCapacity> samples_{};
  size_t begin_ = 0;
  size_t size_ = 0;
};
}
