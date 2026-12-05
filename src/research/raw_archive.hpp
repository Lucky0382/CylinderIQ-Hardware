#pragma once
#include "archive_runtime.hpp"
#include "raw_sample.hpp"

namespace ciq {
using RawRing=ResearchRing<RawSample>;
bool raw_archive_init();
void raw_archive_append(const RawSample* samples,size_t count);
ArchiveInfo raw_archive_info();
ArchiveRead raw_archive_read(const char* expected_boot,uint64_t after,
                             RawRing::Entry* out,size_t limit,
                             ArchiveInfo& info,RawRing::Page& page);
}
