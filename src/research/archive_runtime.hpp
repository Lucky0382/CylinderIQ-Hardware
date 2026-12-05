#pragma once
#include "archive_record.hpp"
#include "research_ring.hpp"

namespace ciq {
using ArchiveRing=ResearchRing<ArchiveRecord>;
constexpr size_t archive_page_limit=32;
struct ArchiveInfo {
    bool available=false;
    char boot_id[33]{};
    size_t capacity=0, allocated_bytes=0;
    uint64_t oldest=0,newest=0,overwritten=0,dropped=0;
};
// Initialize once after network setup; no internal-RAM fallback.
bool archive_init();
void archive_observe(ArchiveRecord record);
ArchiveInfo archive_info();
// expected_boot must match when a cursor is supplied. An empty boot ID
// is allowed only at cursor zero. Snapshot metadata and page are atomic.
enum class ArchiveRead { ok, unavailable, wrong_boot, invalid_cursor, busy };
ArchiveRead archive_read(const char* expected_boot,uint64_t after,
                         ArchiveRing::Entry* out,size_t limit,
                         ArchiveInfo& info,ArchiveRing::Page& page);
}
