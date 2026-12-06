#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>\n#include <map>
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
 },std::size_t maxCommittedBytes=512U*1024U*1024U):regions_(std::move(regions)),maxPages_(maxCommittedBytes/kPageSize){}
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
  if(!length)return true;
  const std::uint64_t firstPage=address/kPageSize;
  const std::uint64_t lastPage=(address+length-1)/kPageSize;
  std::vector<std::uint64_t> missing;
  try {
   missing.reserve(static_cast<std::size_t>(lastPage-firstPage+1));
   for(std::uint64_t page=firstPage;page<=lastPage;++page)
    if(pages_.find(page)==pages_.end())missing.push_back(page);
  } catch (...) { return false; }
  if(missing.size()>maxPages_ || pages_.size()>maxPages_-missing.size())return false;
  try { for(const auto page:missing)pages_.try_emplace(page); }
  catch (...) { for(const auto page:missing)pages_.erase(page); return false; }
  const auto*in=static_cast<const std::uint8_t*>(source);
  for(std::size_t i=0;i<length;++i){const auto a=address+i;pages_.find(a/kPageSize)->second[static_cast<std::size_t>(a%kPageSize)]=in[i];}
  return true;
 }
 bool Read32(std::uint64_t a,std::uint32_t&v)const noexcept{
  std::array<std::uint8_t,4>b{};if((a&3U)||!Read(a,b.data(),4))return false;
  v=(std::uint32_t(b[0])<<24)|(std::uint32_t(b[1])<<16)|(std::uint32_t(b[2])<<8)|b[3];return true;
 }
 bool Read16(std::uint64_t a,std::uint16_t&v)const noexcept{
  std::array<std::uint8_t,2>b{};if((a&1U)||!Read(a,b.data(),2))return false;
  v=static_cast<std::uint16_t>((std::uint16_t(b[0])<<8)|b[1]);return true;
 }
 bool Write16(std::uint64_t a,std::uint16_t v)noexcept{
  const std::array<std::uint8_t,2>b{{static_cast<std::uint8_t>(v>>8),static_cast<std::uint8_t>(v)}};
  return !(a&1U)&&Write(a,b.data(),2);
 }
 bool Write32(std::uint64_t a,std::uint32_t v)noexcept{
  const std::array<std::uint8_t,4>b{{static_cast<std::uint8_t>(v>>24),static_cast<std::uint8_t>(v>>16),static_cast<std::uint8_t>(v>>8),static_cast<std::uint8_t>(v)}};
  return !(a&3U)&&Write(a,b.data(),4);
 }

 // LV2 user-memory allocation arena. Allocations are 64 KiB aligned and
 // remain inside the currently declared 0xC0000000 guest region.
 bool Allocate(std::uint64_t size, std::uint32_t& guestAddress) noexcept {
  constexpr std::uint64_t arenaBegin=0xC0000000ULL, arenaEnd=0xD0000000ULL;
  constexpr std::uint64_t granularity=64ULL*1024ULL;
  if(!size || size>arenaEnd-arenaBegin) return false;
  if(size>UINT64_MAX-(granularity-1)) return false;
  const std::uint64_t rounded=(size+granularity-1)&~(granularity-1);
  std::uint64_t candidate=arenaBegin;
  for(const auto& item:allocations_){
   const auto begin=item.first, end=begin+item.second;
   if(candidate<=begin && rounded<=begin-candidate) break;
   if(candidate<end) candidate=end;
   candidate=(candidate+granularity-1)&~(granularity-1);
  }
  if(candidate>arenaEnd || rounded>arenaEnd-candidate) return false;
  try { allocations_.emplace(candidate,rounded); } catch (...) { return false; }
  guestAddress=static_cast<std::uint32_t>(candidate);
  return true;
 }
 bool Free(std::uint64_t guestAddress) noexcept {
  const auto it=allocations_.find(guestAddress);
  if(it==allocations_.end()) return false;
  const auto first=guestAddress/kPageSize;
  const auto last=(guestAddress+it->second-1)/kPageSize;
  for(auto page=first;page<=last;++page) pages_.erase(page);
  allocations_.erase(it);
  return true;
 }
 std::size_t AllocationCount() const noexcept { return allocations_.size(); }
\n std::size_t CommittedPageCount()const noexcept{return pages_.size();}
 std::size_t CommittedBytes()const noexcept{return pages_.size()*kPageSize;}
 std::size_t MaximumCommittedBytes()const noexcept{return maxPages_*kPageSize;}
 const std::vector<Region>& Regions()const noexcept{return regions_;}
private:
 std::vector<Region> regions_;
 std::unordered_map<std::uint64_t,std::array<std::uint8_t,kPageSize>> pages_;
 std::size_t maxPages_;\n std::map<std::uint64_t,std::uint64_t> allocations_;
};
}
