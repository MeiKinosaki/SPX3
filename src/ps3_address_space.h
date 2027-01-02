#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <map>
#include <limits>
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
 },std::size_t maxCommittedBytes=512U*1024U*1024U):regions_(std::move(regions)),maxPages_(maxCommittedBytes/kPageSize),normalMaxPages_(maxPages_){}
 bool IsMapped(std::uint64_t address,std::size_t length,Access access) const noexcept {
  if(!length)return true;
  if(address>UINT64_MAX-(length-1))return false;
  std::uint64_t current=address;
  const std::uint64_t last=address+length-1;
  while(current<=last){
   std::uint64_t coveredThrough=current;
   bool foundPermittedRegion=false;
   for(const auto&r:regions_){
    if(!r.size||r.base>UINT64_MAX-(r.size-1))continue;
    const auto regionLast=r.base+r.size-1;
    const bool permitted=access==Access::Read?r.readable:r.writable;
    if(permitted&&r.base<=current&&current<=regionLast){
     foundPermittedRegion=true;
     coveredThrough=std::max(coveredThrough,std::min(last,regionLast));
    }
   }
   if(!foundPermittedRegion)return false;
   if(coveredThrough==last)return true;
   current=coveredThrough+1U;
  }
  return true;
 }
 bool Read(std::uint64_t address,void* destination,std::size_t length) const noexcept {
  if(!destination&&length)return false;
  if(!IsMapped(address,length,Access::Read))return false;
  auto* out = static_cast<std::uint8_t*>(destination);
  std::size_t remaining = length;
  std::uint64_t current = address;
  while (remaining != 0U) {
   const auto pageOffset = static_cast<std::size_t>(current % kPageSize);
   const auto chunk = std::min(remaining, kPageSize - pageOffset);
   const auto page = pages_.find(current / kPageSize);
   if (page == pages_.end()) std::memset(out, 0, chunk);
   else std::memcpy(out, page->second.data() + pageOffset, chunk);
   out += chunk;
   current += chunk;
   remaining -= chunk;
  }
  return true;
 }
 bool Write(std::uint64_t address,const void* source,std::size_t length) noexcept {
  if(!source&&length)return false;
  if(!IsMapped(address,length,Access::Write))return false;
  if(!length)return true;
  const std::uint64_t firstPage=address/kPageSize;
  const std::uint64_t lastPage=(address+length-1)/kPageSize;
  // A successful write must have every touched page committed at once.
  // Reject impossible spans before reserving or walking a potentially huge
  // page list; this bounds preflight work by the guest-memory page budget.
  if (lastPage - firstPage + 1U > maxPages_) return false;
  // The overwhelmingly common small guest stores fit in one page. Commit
  // that page directly instead of allocating a temporary vector on every write.
  if (firstPage == lastPage) {
   auto page = pages_.find(firstPage);
   if (page == pages_.end()) {
    if (pages_.size() >= maxPages_) return false;
    try { page = pages_.try_emplace(firstPage).first; }
    catch (...) { return false; }
   }
   const auto offset = static_cast<std::size_t>(address % kPageSize);
   std::memcpy(page->second.data() + offset, source, length);
   return true;
  }
  std::vector<std::uint64_t> missing;
  try {
   missing.reserve(static_cast<std::size_t>(lastPage-firstPage+1));
   for(std::uint64_t page=firstPage;page<=lastPage;++page)
    if(pages_.find(page)==pages_.end())missing.push_back(page);
  } catch (...) { return false; }
  if(missing.size()>maxPages_ || pages_.size()>maxPages_-missing.size())return false;
  try { for(const auto page:missing)pages_.try_emplace(page); }
  catch (...) { for(const auto page:missing)pages_.erase(page); return false; }
  const auto* in = static_cast<const std::uint8_t*>(source);
  std::size_t remaining = length;
  std::uint64_t current = address;
  while (remaining != 0U) {
   const auto pageOffset = static_cast<std::size_t>(current % kPageSize);
   const auto chunk = std::min(remaining, kPageSize - pageOffset);
   auto page = pages_.find(current / kPageSize);
   if (page == pages_.end()) return false; // All pages were committed above.
   std::memcpy(page->second.data() + pageOffset, in, chunk);
   in += chunk;
   current += chunk;
   remaining -= chunk;
  }
  return true;
 }
 bool Read64(std::uint64_t a,std::uint64_t&v)const noexcept{
  std::array<std::uint8_t,8>b{};if((a&3U)||!Read(a,b.data(),8))return false;
  v=0;for(const auto byte:b)v=(v<<8)|byte;return true;
 }
 bool Write64(std::uint64_t a,std::uint64_t v)noexcept{
  if(a&3U)return false;std::array<std::uint8_t,8>b{};
  for(unsigned i=0;i<8;++i)b[i]=static_cast<std::uint8_t>(v>>(56U-i*8U));
  return Write(a,b.data(),b.size());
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


 // Check the page-rounded commit cost for a set of disjoint guest ranges
 // before a loader starts modifying guest memory.
 bool CanCommitRanges(const std::vector<std::pair<std::uint64_t, std::uint64_t>>& ranges) const noexcept {
  std::vector<std::uint64_t> required;
  try {
   for (const auto& range : ranges) {
    const auto base = range.first, size = range.second;
    if (!size || size > UINT64_MAX - base ||
        size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
        !IsMapped(base, static_cast<std::size_t>(size), Access::Write)) return false;
    const auto first = base / kPageSize;
    const auto last = (base + size - 1U) / kPageSize;
    if (last - first > maxPages_) return false;
    for (auto page = first; page <= last; ++page)
     if (pages_.find(page) == pages_.end()) required.push_back(page);
   }
   std::sort(required.begin(), required.end());
   required.erase(std::unique(required.begin(), required.end()), required.end());
  } catch (...) { return false; }
  return required.size() <= maxPages_ - std::min(pages_.size(), maxPages_);
 }

 // A compact rollback image for pages that were already committed before
 // a loader transaction. Uncommitted pages are represented by absence and
 // are handled separately by RollbackCommittedPages.
 struct PageSnapshot {
  std::uint64_t pageNumber = 0;
  std::array<std::uint8_t, kPageSize> bytes{};
 };
 bool SnapshotCommittedPages(
     const std::vector<std::pair<std::uint64_t, std::uint64_t>>& ranges,
     std::vector<PageSnapshot>& snapshots) const noexcept {
  std::vector<std::uint64_t> pageNumbers;
  try {
   for (const auto& range : ranges) {
    const auto base = range.first, size = range.second;
    if (!size || size > UINT64_MAX - base ||
        size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
        !IsMapped(base, static_cast<std::size_t>(size), Access::Write)) return false;
    const auto first = base / kPageSize;
    const auto last = (base + size - 1U) / kPageSize;
    if (last - first > maxPages_) return false;
    for (auto page = first; page <= last; ++page)
     if (pages_.find(page) != pages_.end()) pageNumbers.push_back(page);
   }
   std::sort(pageNumbers.begin(), pageNumbers.end());
   pageNumbers.erase(std::unique(pageNumbers.begin(), pageNumbers.end()), pageNumbers.end());
   if (pageNumbers.size() > snapshots.max_size() - snapshots.size()) return false;
   snapshots.reserve(snapshots.size() + pageNumbers.size());
   for (const auto page : pageNumbers) {
    const auto found = pages_.find(page);
    if (found == pages_.end()) continue;
    PageSnapshot snapshot;
    snapshot.pageNumber = page;
    snapshot.bytes = found->second;
    snapshots.push_back(std::move(snapshot));
   }
  } catch (...) { return false; }
  return true;
 }
 void RestorePageSnapshots(const std::vector<PageSnapshot>& snapshots) noexcept {
  for (const auto& snapshot : snapshots) {
   const auto found = pages_.find(snapshot.pageNumber);
   if (found != pages_.end()) found->second = snapshot.bytes;
  }
 }

 // Atomically commit all pages touched by a collection of guest ranges.
 // Only pages created by this call are reported, so callers can safely roll
 // them back without disturbing memory that existed before the operation.
 bool CommitRanges(const std::vector<std::pair<std::uint64_t, std::uint64_t>>& ranges,
                   std::vector<std::uint64_t>& newlyCommitted) noexcept {
  std::vector<std::uint64_t> required;
  try {
   for (const auto& range : ranges) {
    const auto base = range.first, size = range.second;
    if (!size || size > UINT64_MAX - base ||
        size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
        !IsMapped(base, static_cast<std::size_t>(size), Access::Write)) return false;
    const auto first = base / kPageSize;
    const auto last = (base + size - 1U) / kPageSize;
    if (last - first > maxPages_) return false;
    for (auto page = first; page <= last; ++page)
     if (pages_.find(page) == pages_.end()) required.push_back(page);
   }
   std::sort(required.begin(), required.end());
   required.erase(std::unique(required.begin(), required.end()), required.end());
  } catch (...) { return false; }
  if (required.size() > maxPages_ - std::min(pages_.size(), maxPages_)) return false;
  std::vector<std::uint64_t> committed;
  try {
   if (required.size() > newlyCommitted.max_size() - newlyCommitted.size()) return false;
   newlyCommitted.reserve(newlyCommitted.size() + required.size());
   committed.reserve(required.size());
   for (const auto page : required) {
    const auto inserted = pages_.try_emplace(page).second;
    if (inserted) committed.push_back(page);
   }
  } catch (...) {
   for (const auto page : committed) pages_.erase(page);
   return false;
  }
  newlyCommitted.insert(newlyCommitted.end(), committed.begin(), committed.end());
  return true;
 }
 void RollbackCommittedPages(const std::vector<std::uint64_t>& pageNumbers) noexcept {
  for (const auto page : pageNumbers) pages_.erase(page);
 }

 bool ReserveRange(std::uint64_t base, std::uint64_t size) noexcept {
  if (!size || size > UINT64_MAX - base ||
      size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
      !IsMapped(base, static_cast<std::size_t>(size), Access::Write)) return false;
  const auto end = base + size;
  for (const auto& range : reservedRanges_) {
   const auto otherEnd = range.first + range.second;
   if (base < otherEnd && range.first < end) return false;
  }
  for (const auto& item : allocations_) {
   const auto otherEnd = item.first + item.second;
   if (base < otherEnd && item.first < end) return false;
  }
  try { reservedRanges_.emplace_back(base, size); }
  catch (...) { return false; }
  return true;
 }
 bool UnreserveRange(std::uint64_t base) noexcept {
  for (auto it = reservedRanges_.begin(); it != reservedRanges_.end(); ++it) {
   if (it->first == base) { reservedRanges_.erase(it); return true; }
  }
  return false;
 }

 // LV2 user-memory allocation arena. Allocations are 64 KiB aligned and
 // remain inside the currently declared 0xC0000000 guest region.
 bool Allocate(std::uint64_t size, std::uint64_t alignment, std::uint32_t& guestAddress) noexcept {
  constexpr std::uint64_t arenaBegin=0xC0000000ULL, arenaEnd=0xD0000000ULL;
  if (!size || (alignment != 0x10000ULL && alignment != 0x100000ULL) || size > arenaEnd-arenaBegin) return false;
  const std::uint64_t granularity = alignment;
  if (size > UINT64_MAX - (granularity - 1)) return false;
  const std::uint64_t rounded = (size + granularity - 1) & ~(granularity - 1);
  std::uint64_t candidate=arenaBegin;
  for (;;) {
   if (candidate > arenaEnd || rounded > arenaEnd - candidate) return false;
   std::uint64_t nextCandidate = candidate;
   bool conflict = false;
   for (const auto& item : allocations_) {
    const auto begin = item.first, end = begin + item.second;
    if (candidate < end && begin < candidate + rounded) {
     nextCandidate = std::max(nextCandidate, end);
     conflict = true;
    }
   }
   for (const auto& range : reservedRanges_) {
    const auto begin = range.first, end = begin + range.second;
    if (candidate < end && begin < candidate + rounded) {
     nextCandidate = std::max(nextCandidate, end);
     conflict = true;
    }
   }
   if (!conflict) break;
   candidate = (nextCandidate + granularity - 1) & ~(granularity - 1);
  }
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

 static constexpr std::size_t kPressureCommitBudgetBytes = 128U * 1024U * 1024U;
 bool SetMaximumCommittedBytes(std::size_t bytes) noexcept {
  if (bytes < CommittedBytes()) return false;
  normalMaxPages_ = bytes / kPageSize;
  maxPages_ = memoryPressure_
      ? std::max(pages_.size(), std::min(normalMaxPages_, kPressureCommitBudgetBytes / kPageSize))
      : normalMaxPages_;
  return true;
 }
 void ApplyMemoryPressure(bool active) noexcept {
  memoryPressure_ = active;
  maxPages_ = active
      ? std::max(pages_.size(), std::min(normalMaxPages_, kPressureCommitBudgetBytes / kPageSize))
      : normalMaxPages_;
 }
 bool IsMemoryPressureActive() const noexcept { return memoryPressure_; }
 std::size_t CommittedPageCount()const noexcept{return pages_.size();}
 std::size_t CommittedBytes()const noexcept{return pages_.size()*kPageSize;}
 std::size_t MaximumCommittedBytes()const noexcept{return maxPages_*kPageSize;}
 const std::vector<Region>& Regions()const noexcept{return regions_;}
private:
 std::vector<Region> regions_;
 std::unordered_map<std::uint64_t,std::array<std::uint8_t,kPageSize>> pages_;
 std::size_t maxPages_;
 std::size_t normalMaxPages_;
 bool memoryPressure_ = false;
 std::map<std::uint64_t,std::uint64_t> allocations_;
 std::vector<std::pair<std::uint64_t,std::uint64_t>> reservedRanges_;
};
}
