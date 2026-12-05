#pragma once
#include "draw_energy.hpp"
namespace ciq {
struct DrawEvidence {bool complete=false;SourceBracket source{};DrawHeat heat{};ComparisonPair comparison{};};
DrawEvidence draw_evidence(const char* boot,uint64_t start,uint64_t stop,uint32_t revision,double upstream_threshold,double min_l,double estimate_l,double max_l);
}
