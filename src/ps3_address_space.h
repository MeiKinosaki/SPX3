#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <unordered_map>
#include <vector>
namespace spx3::memory {
enum class Access { Read, Write };
struct Region { std::uint64_t base; std::uint64_t size; bool readable; bool writable; };
class AddressSpace {
public:
 static constexpr std::size_t kPageSize=4096;
 explicit AddressSpace(std::vector<Region> regions={
  {0x00000000ULL,256ULL*1024ULL*1024ULL,true,true},
  {0xC0000000ULL,256ULL*1024ULL*1024ULL,true,true},
  {0xE0000000ULL,256ULL*1024ULL,true,true}
 }):regions_(std::move(regions)){}
 bool IsMapped(std::uint64_t address,std::size_t length,Access access) const noexcept {
  if(!length)return true;
  if(address>UINT64_MAX-(length-1))return false;
  const auto last=address+length-1;
  for(const auto&r:regions_){
   if(!r.size||r.base>UINT64_MAX-(r.size-1))continue;
   if(address>=r.base&&last<=r.base+r.size-1)return access==Access::Read?r.readable:r.writable;
  } return false;
 }
 bool Read(std::uint64_t address,void* destination,std::size_t length) const noexcept {
  if(!destination&&length)return false;
  if(!IsMapped(address,length,Access::Read))return false;
  auto*out=static_cast<std::uint8_t*>(destination);
  for(std::size_t i=0;i<length;++i){const auto a=address+i;const auto p=pages_.find(a/kPageSize);out[i]=p==pages_.end()?0:p->second[static_cast<std::size_t>(a%kPageSize)];}
  return true;
 }
 bool Write(std::uint64_t address,const void* source,std::size_t length) noexcept {
  if(!source&&length)return false;
  if(!IsMapped(address,length,Access::Write))return false;
  const auto*in=static_cast<const std::uint8_t*>(source);
  for(std::size_t i=0;i<length;++i){const auto a=address+i;pages_[a/kPageSize][static_cast<std::size_t>(a%kPageSize)]=in[i];}
  return true;
 }
 bool Read32(std::uint64_t a,std::uint32_t&v)const noexcept{
  std::array<std::uint8_t,4>b{};if((a&3U)||!Read(a,b.data(),4))return false;
  v=(std::uint32_t(b[0])<<24)|(std::uint32_t(b[1])<<16)|(std::uint32_t(b[2])<<8)|b[3];return true;
 }
 bool Write32(std::uint64_t a,std::uint32_t v)noexcept{
  const std::array<std::uint8_t,4>b{{static_cast<std::uint8_t>(v>>24),static_cast<std::uint8_t>(v>>16),static_cast<std::uint8_t>(v>>8),static_cast<std::uint8_t>(v)}};
  return !(a&3U)&&Write(a,b.data(),4);
 }
 std::size_t CommittedPageCount()const noexcept{return pages_.size();}
 std::size_t CommittedBytes()const noexcept{return pages_.size()*kPageSize;}
 const std::vector<Region>& Regions()const noexcept{return regions_;}
private:
 std::vector<Region> regions_;
 std::unordered_map<std::uint64_t,std::array<std::uint8_t,kPageSize>> pages_;
};
}
