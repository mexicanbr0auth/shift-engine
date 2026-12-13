#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <chrono>
#include <thread>
#include "drive/netplay.h"
#include "drive/netplay_transport.h"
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
  // A small render-delay buffer interpolates motion and takes the short route across +/-pi.
  {
    drive::netplay::VehicleStateBuffer buffer;
    drive::netplay::VehicleState a{0xCAFE,11,1,7,0,0,0,3.10f,10}, b=a, sampled{};
    b.sequence=2; b.x=10; b.heading=-3.10f; b.speed_mps=20;
    check(buffer.push(a,1000000)&&buffer.push(b,1100000),"buffer accepts ordered states");
    check(buffer.sample(1050000,sampled),"sample interpolated state");
    check(std::fabs(sampled.x-5.0f)<1e-5f&&std::fabs(sampled.speed_mps-15.0f)<1e-5f,
          "interpolate position and speed");
    check(std::fabs(std::fabs(sampled.heading)-3.14159265f)<0.01f,"interpolate heading over short arc");
    check(!buffer.push(b,1200000),"buffer rejects duplicate sequence");
    check(buffer.fresh(1200000)&&!buffer.fresh(2200001),"buffer reports stale peer state");
    buffer.clear(); check(buffer.size()==0&&!buffer.sample(2000000,sampled),"clear interpolation buffer");
  }
  // Two non-blocking localhost peers exercise endpoint pinning and state exchange.
  {
    using namespace std::chrono;
    const uint16_t port=uint16_t(40000+(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count()%20000));
    drive::netplay::PeerTransport host,client;std::string error;
    check(host.open_host(port,0xCAFE,11,&error),"open UDP host");
    check(client.open_join("127.0.0.1",port,0xCAFE,22,&error),"open UDP client");
    drive::netplay::VehicleState cs{0xCAFE,22,1,7,4,0,9,0.3f,12},hs{};
    bool got_host=false;
    for(int i=0;i<100&&!got_host;++i){client.send(cs);got_host=host.receive(hs);if(!got_host)std::this_thread::sleep_for(milliseconds(2));}
    check(got_host&&hs.peer==22&&hs.sequence==1,"host receives joining peer");
    drive::netplay::VehicleState back{0xCAFE,11,1,8,5,0,10,0.5f,14},received{};
    bool got_client=false;
    for(int i=0;i<100&&!got_client;++i){host.send(back);got_client=client.receive(received);if(!got_client)std::this_thread::sleep_for(milliseconds(2));}
    check(got_client&&received.peer==11&&client.connected()&&host.connected(),"host replies and peers connect");
    cs.sequence=1;client.send(cs);std::this_thread::sleep_for(milliseconds(2));
    check(!host.receive(hs),"drop duplicate sequence");
    cs.sequence=2;client.send(cs);got_host=false;
    for(int i=0;i<100&&!got_host;++i){got_host=host.receive(hs);if(!got_host)std::this_thread::sleep_for(milliseconds(2));}
    check(got_host&&hs.sequence==2,"accept newer state");
  }
  return fail?1:0;
}
