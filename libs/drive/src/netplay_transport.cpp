#include "drive/netplay_transport.h"
#include <array>
#include <cstring>
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace drive::netplay {
struct PeerTransport::Impl {
#if defined(_WIN32)
  using Socket=SOCKET; static constexpr Socket kInvalid=INVALID_SOCKET;
  static void close_socket(Socket s){closesocket(s);}
#else
  using Socket=int; static constexpr Socket kInvalid=-1;
  static void close_socket(Socket s){::close(s);}
#endif
  Socket socket=kInvalid;
  sockaddr_in endpoint{};
  bool have_endpoint=false, host=false, linked=false;
  uint64_t session=0;
  uint32_t peer=0, remote_peer=0, last_sequence=0;
  bool have_remote_peer=false, have_sequence=false;
  static bool nonblocking(Socket s) {
#if defined(_WIN32)
    u_long enabled=1; return ioctlsocket(s,FIONBIO,&enabled)==0;
#else
    const int flags=fcntl(s,F_GETFL,0); return flags>=0&&fcntl(s,F_SETFL,flags|O_NONBLOCK)==0;
#endif
  }
};
PeerTransport::PeerTransport():impl_(std::make_unique<Impl>()){}
PeerTransport::~PeerTransport(){close();}
void PeerTransport::close(){
  if(!impl_)return;
  if(impl_->socket!=Impl::kInvalid)Impl::close_socket(impl_->socket);
  impl_->socket=Impl::kInvalid; impl_->have_endpoint=false; impl_->host=false; impl_->linked=false;
  impl_->session=0; impl_->peer=0; impl_->remote_peer=0; impl_->have_remote_peer=false; impl_->have_sequence=false;
}
bool PeerTransport::open_host(uint16_t port,uint64_t session,uint32_t local_peer,std::string* error){
  close(); auto fail=[&](const char*m){if(error)*error=m;close();return false;};
  if(!port||!session||!local_peer)return fail("port, session, and peer id must be nonzero");
#if defined(_WIN32)
  static const bool winsock_ready=[] {WSADATA d{};return WSAStartup(MAKEWORD(2,2),&d)==0;}();
  if(!winsock_ready)return fail("Winsock initialization failed");
#endif
  impl_->socket=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
  if(impl_->socket==Impl::kInvalid)return fail("UDP socket creation failed");
  sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_ANY);addr.sin_port=htons(port);
  if(::bind(impl_->socket,reinterpret_cast<const sockaddr*>(&addr),sizeof(addr))!=0)return fail("UDP bind failed");
  if(!Impl::nonblocking(impl_->socket))return fail("could not set UDP socket nonblocking");
  impl_->host=true;impl_->session=session;impl_->peer=local_peer;return true;
}
bool PeerTransport::open_join(const std::string& host_ipv4,uint16_t port,uint64_t session,uint32_t local_peer,std::string* error){
  close();auto fail=[&](const char*m){if(error)*error=m;close();return false;};
  if(!port||!session||!local_peer)return fail("port, session, and peer id must be nonzero");
#if defined(_WIN32)
  static const bool winsock_ready=[] {WSADATA d{};return WSAStartup(MAKEWORD(2,2),&d)==0;}();
  if(!winsock_ready)return fail("Winsock initialization failed");
#endif
  impl_->socket=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
  if(impl_->socket==Impl::kInvalid)return fail("UDP socket creation failed");
  impl_->endpoint.sin_family=AF_INET;impl_->endpoint.sin_port=htons(port);
  if(inet_pton(AF_INET,host_ipv4.c_str(),&impl_->endpoint.sin_addr)!=1)return fail("invalid host IPv4 address");
  impl_->have_endpoint=true;
  if(!Impl::nonblocking(impl_->socket))return fail("could not set UDP socket nonblocking");
  impl_->host=false;impl_->session=session;impl_->peer=local_peer;return true;
}
bool PeerTransport::send(const VehicleState& state){
  if(!impl_||impl_->socket==Impl::kInvalid||state.session!=impl_->session||state.peer!=impl_->peer)return false;
  std::array<uint8_t,kPacketBytes> packet{};if(!encode(state,packet))return false;
  if(impl_->host&&!impl_->have_endpoint)return false;
#if defined(_WIN32)
  const int sent=sendto(impl_->socket,reinterpret_cast<const char*>(packet.data()),int(packet.size()),0,
      reinterpret_cast<const sockaddr*>(&impl_->endpoint),sizeof(impl_->endpoint));
#else
  const auto sent=sendto(impl_->socket,packet.data(),packet.size(),0,
      reinterpret_cast<const sockaddr*>(&impl_->endpoint),sizeof(impl_->endpoint));
#endif
  return sent==static_cast<decltype(sent)>(packet.size());
}
bool PeerTransport::receive(VehicleState& out){
  if(!impl_||impl_->socket==Impl::kInvalid)return false;
  bool got=false;VehicleState newest{};
  // Bound work per frame even if malformed datagrams flood the socket queue.
  for(int i=0;i<16;++i){
    std::array<uint8_t,kPacketBytes+1> bytes{};sockaddr_in from{};
#if defined(_WIN32)
    int from_len=sizeof(from);const int n=recvfrom(impl_->socket,reinterpret_cast<char*>(bytes.data()),int(bytes.size()),0,
        reinterpret_cast<sockaddr*>(&from),&from_len);
#else
    socklen_t from_len=sizeof(from);const auto n=recvfrom(impl_->socket,bytes.data(),bytes.size(),0,
        reinterpret_cast<sockaddr*>(&from),&from_len);
#endif
    if(n<0)break;
    VehicleState state{};if(!decode(bytes.data(),static_cast<size_t>(n),state)||state.session!=impl_->session||state.peer==impl_->peer)continue;
    if(impl_->host){
      if(!impl_->have_endpoint){impl_->endpoint=from;impl_->have_endpoint=true;}
      else if(from.sin_addr.s_addr!=impl_->endpoint.sin_addr.s_addr||from.sin_port!=impl_->endpoint.sin_port)continue;
    }else if(from.sin_addr.s_addr!=impl_->endpoint.sin_addr.s_addr||from.sin_port!=impl_->endpoint.sin_port)continue;
    if(impl_->have_remote_peer&&state.peer!=impl_->remote_peer)continue;
    if(impl_->have_sequence){const uint32_t delta=state.sequence-impl_->last_sequence;if(delta==0||delta>=0x80000000u)continue;}
    impl_->remote_peer=state.peer;impl_->have_remote_peer=true;
    impl_->last_sequence=state.sequence;impl_->have_sequence=true;impl_->linked=true;newest=state;got=true;
  }
  if(got)out=newest;return got;
}
bool PeerTransport::connected()const{return impl_&&impl_->linked;}
} // namespace drive::netplay
