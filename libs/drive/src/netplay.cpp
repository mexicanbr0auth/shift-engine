#include "drive/netplay.h"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace drive::netplay {
namespace {
constexpr uint32_t kMagic=0x53484E50;
constexpr size_t kCrcOffset=kPacketBytes-4;
void put16(uint8_t*p,uint16_t v){p[0]=uint8_t(v>>8);p[1]=uint8_t(v);}
void put32(uint8_t*p,uint32_t v){p[0]=uint8_t(v>>24);p[1]=uint8_t(v>>16);p[2]=uint8_t(v>>8);p[3]=uint8_t(v);}
void put64(uint8_t*p,uint64_t v){put32(p,uint32_t(v>>32));put32(p+4,uint32_t(v));}
uint16_t get16(const uint8_t*p){return uint16_t((uint16_t(p[0])<<8)|p[1]);}
uint32_t get32(const uint8_t*p){return(uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];}
uint64_t get64(const uint8_t*p){return(uint64_t(get32(p))<<32)|get32(p+4);}
void putf(uint8_t*p,float f){uint32_t u;std::memcpy(&u,&f,4);put32(p,u);}
float getf(const uint8_t*p){uint32_t u=get32(p);float f;std::memcpy(&f,&u,4);return f;}
uint32_t crc32(const uint8_t*p,size_t n){uint32_t c=0xFFFFFFFFu;for(size_t i=0;i<n;++i){c^=p[i];for(int b=0;b<8;++b)c=(c>>1)^(0xEDB88320u&(0u-(c&1u)));}return ~c;}
bool valid(const VehicleState&s){constexpr float lim=10000000.0f;return s.session&&s.peer&&std::isfinite(s.x)&&std::isfinite(s.y)&&std::isfinite(s.z)&&std::isfinite(s.heading)&&std::isfinite(s.speed_mps)&&std::fabs(s.x)<=lim&&std::fabs(s.y)<=lim&&std::fabs(s.z)<=lim&&std::fabs(s.heading)<=1000.0f&&std::fabs(s.speed_mps)<=250.0f;}
}
bool encode(const VehicleState&s,std::array<uint8_t,kPacketBytes>&o){if(!valid(s))return false;o.fill(0);put32(o.data(),kMagic);put16(o.data()+4,kProtocolVersion);put16(o.data()+6,kPacketBytes);put64(o.data()+8,s.session);put32(o.data()+16,s.peer);put32(o.data()+20,s.sequence);put32(o.data()+24,s.car_key);putf(o.data()+28,s.x);putf(o.data()+32,s.y);putf(o.data()+36,s.z);putf(o.data()+40,s.heading);putf(o.data()+44,s.speed_mps);put32(o.data()+kCrcOffset,crc32(o.data(),kCrcOffset));return true;}
bool decode(const uint8_t*d,size_t n,VehicleState&o){if(!d||n!=kPacketBytes||get32(d)!=kMagic||get16(d+4)!=kProtocolVersion||get16(d+6)!=kPacketBytes||get32(d+kCrcOffset)!=crc32(d,kCrcOffset))return false;VehicleState s;s.session=get64(d+8);s.peer=get32(d+16);s.sequence=get32(d+20);s.car_key=get32(d+24);s.x=getf(d+28);s.y=getf(d+32);s.z=getf(d+36);s.heading=getf(d+40);s.speed_mps=getf(d+44);if(!valid(s))return false;o=s;return true;}

bool VehicleStateBuffer::push(const VehicleState& state, uint64_t received_at_us) {
  if (!valid(state)) return false;
  if (size_ != 0) {
    const size_t newest_index = (begin_ + size_ - 1u) % kCapacity;
    Sample& newest = samples_[newest_index];
    if (state.session != newest.state.session || state.peer != newest.state.peer) return false;
    const uint32_t sequence_delta = state.sequence - newest.state.sequence;
    if (sequence_delta == 0u || sequence_delta >= 0x80000000u) return false;
    if (received_at_us < newest.received_at_us) return false;
    if (received_at_us == newest.received_at_us) {
      newest.state = state;
      return true;
    }
  }
  size_t index;
  if (size_ < kCapacity) {
    index = (begin_ + size_) % kCapacity;
    ++size_;
  } else {
    index = begin_;
    begin_ = (begin_ + 1u) % kCapacity;
  }
  samples_[index] = {state, received_at_us};
  return true;
}

bool VehicleStateBuffer::sample(uint64_t target_time_us, VehicleState& out) const {
  if (size_ == 0) return false;
  const Sample& first = samples_[begin_];
  if (target_time_us <= first.received_at_us) {
    out = first.state;
    return true;
  }
  for (size_t i = 1; i < size_; ++i) {
    const Sample& a = samples_[(begin_ + i - 1u) % kCapacity];
    const Sample& b = samples_[(begin_ + i) % kCapacity];
    if (target_time_us > b.received_at_us) continue;
    const uint64_t span = b.received_at_us - a.received_at_us;
    const float t = span == 0 ? 1.0f : static_cast<float>(target_time_us - a.received_at_us) /
                                              static_cast<float>(span);
    out = a.state;
    out.sequence = b.state.sequence;
    out.car_key = t < 1.0f ? a.state.car_key : b.state.car_key;
    out.x += (b.state.x - a.state.x) * t;
    out.y += (b.state.y - a.state.y) * t;
    out.z += (b.state.z - a.state.z) * t;
    constexpr float kTau = 6.2831853071795864769f;
    const float heading_delta = std::remainder(b.state.heading - a.state.heading, kTau);
    out.heading = a.state.heading + heading_delta * t;
    out.speed_mps += (b.state.speed_mps - a.state.speed_mps) * t;
    return true;
  }
  out = samples_[(begin_ + size_ - 1u) % kCapacity].state;
  return true;
}

bool VehicleStateBuffer::sample_extrapolated(uint64_t target_time_us, VehicleState& out,
                                             uint64_t max_extrapolate_us) const {
  if (!sample(target_time_us, out)) return false;
  if (size_ < 2) return true;
  const Sample& newest = samples_[(begin_ + size_ - 1u) % kCapacity];
  if (target_time_us <= newest.received_at_us) return true;
  const Sample& prev = samples_[(begin_ + size_ - 2u) % kCapacity];
  const uint64_t span = newest.received_at_us - prev.received_at_us;
  if (span == 0) return true;
  const uint64_t ahead = std::min(target_time_us - newest.received_at_us, max_extrapolate_us);
  const float t = static_cast<float>(ahead) / static_cast<float>(span);
  out = newest.state;
  out.x += (newest.state.x - prev.state.x) * t;
  out.y += (newest.state.y - prev.state.y) * t;
  out.z += (newest.state.z - prev.state.z) * t;
  constexpr float kTau = 6.2831853071795864769f;
  out.heading = newest.state.heading +
                std::remainder(newest.state.heading - prev.state.heading, kTau) * t;
  return true;
}

bool VehicleStateBuffer::fresh(uint64_t now_us, uint64_t timeout_us) const {
  if (size_ == 0) return false;
  const uint64_t newest_time = samples_[(begin_ + size_ - 1u) % kCapacity].received_at_us;
  return now_us >= newest_time && now_us - newest_time <= timeout_us;
}

void VehicleStateBuffer::clear() {
  begin_ = 0;
  size_ = 0;
}
}
