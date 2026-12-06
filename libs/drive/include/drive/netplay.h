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
}
