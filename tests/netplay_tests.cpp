#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include "drive/netplay.h"
int main(){
  int fail=0;
  auto check=[&](bool ok,const char*what){if(!ok){std::printf("FAIL %s\n",what);++fail;}};
  drive::netplay::VehicleState in{0x0123456789ABCDEFULL,7,42,0xAABBCCDD,12.5f,-2.0f,900.25f,1.2f,83.75f},out{};
  std::array<uint8_t,drive::netplay::kPacketBytes> bytes{};
  check(drive::netplay::encode(in,bytes),"encode valid state");
  check(drive::netplay::decode(bytes.data(),bytes.size(),out),"decode valid packet");
  check(out.session==in.session&&out.peer==in.peer&&out.sequence==in.sequence&&out.car_key==in.car_key,"integer fields round-trip");
  check(std::fabs(out.x-in.x)<1e-6f&&std::fabs(out.speed_mps-in.speed_mps)<1e-6f,"float fields round-trip");
  check(!drive::netplay::decode(bytes.data(),bytes.size()-1,out),"reject truncated packet");
  bytes[32]^=1; check(!drive::netplay::decode(bytes.data(),bytes.size(),out),"reject corrupt packet");
  in.x=std::numeric_limits<float>::quiet_NaN(); check(!drive::netplay::encode(in,bytes),"reject NaN state");
  in.x=0;in.speed_mps=300;check(!drive::netplay::encode(in,bytes),"reject impossible speed");
  return fail?1:0;
}
