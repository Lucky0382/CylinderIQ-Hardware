#pragma once
#include "draw_energy.hpp"
namespace ciq {
struct ScenarioRange {double lo=0,mid=0,hi=0;};
inline bool range_valid(const ScenarioRange& r,double max){
    return std::isfinite(r.lo)&&std::isfinite(r.mid)&&std::isfinite(r.hi)&&r.lo>=0&&r.lo<=r.mid&&r.mid<=r.hi&&r.hi<=max;
}
struct BudgetResult {bool valid=false;ScenarioRange heat{},loss{},change{},final{};bool final_known=false;};
inline BudgetResult energy_budget(ScenarioRange electrical,ScenarioRange draw,ScenarioRange efficiency,ScenarioRange daily_loss,
                                   uint64_t duration_ms,const ScenarioRange* initial=nullptr){
    BudgetResult r;
    if(!duration_ms||duration_ms>3600000||!range_valid(electrical,100)||!range_valid(draw,100)||
       !range_valid(efficiency,1)||!range_valid(daily_loss,100)||(initial&&!range_valid(*initial,1000)))return r;
    const double days=double(duration_ms)/86400000.0;
    r.heat={electrical.lo*efficiency.lo,electrical.mid*efficiency.mid,electrical.hi*efficiency.hi};
    r.loss={daily_loss.lo*days,daily_loss.mid*days,daily_loss.hi*days};
    r.change={r.heat.lo-draw.hi-r.loss.hi,r.heat.mid-draw.mid-r.loss.mid,r.heat.hi-draw.lo-r.loss.lo};
    r.valid=true;
    if(initial){r.final_known=true;r.final={initial->lo+r.change.lo,initial->mid+r.change.mid,initial->hi+r.change.hi};}
    return r;
}
// Evidence gate: no other observed mains flow throughout the outer aligned
// interval. Either zero edges, or one exact locked start/stop pair.
class BudgetFlowWindow {
public:
    BudgetFlowWindow(uint64_t start,uint64_t stop,uint64_t draw_start=0,uint64_t draw_stop=0)
        :start_(start),stop_(stop),draw_start_(draw_start),draw_stop_(draw_stop){}
    void add(uint64_t seq,const ArchiveRecord& r){
        if(done_||!seq)return;
        if(!begun_&&r.mono_ms<=start_){prev_=r;prev_seq_=seq;have_=true;return;}
        if(!begun_){
            begun_=true;
            if(!have_||start_-prev_.mono_ms>3000||!(prev_.flags&flow_known)||(prev_.flags&flow_active)){fail();return;}
            first_seq_=prev_seq_;revision_=prev_.sensor_revision;
        }
        if(seq!=prev_seq_+1||r.mono_ms<prev_.mono_ms||r.mono_ms-prev_.mono_ms>3000||
           !(r.flags&flow_known)||r.sensor_revision!=revision_||r.capacity_l!=prev_.capacity_l||
           r.target_c!=prev_.target_c){fail();return;}
        const bool active=(r.flags&flow_active)!=0,was=(prev_.flags&flow_active)!=0;
        if(active!=was){
            if(prev_.flow_sequence==UINT64_MAX||r.flow_sequence!=prev_.flow_sequence+1||r.flow_edge_ms>r.mono_ms||
               (r.flow_edge_ms<prev_.mono_ms&&prev_.mono_ms-r.flow_edge_ms>100)){fail();return;}
            // Ignore transitions strictly after the requested outer end.
            if(r.flow_edge_ms<=stop_){
                if(!draw_start_||r.flow_edge_ms<start_||
                   (active?(edges_!=0||r.flow_edge_ms!=draw_start_):(edges_!=1||r.flow_edge_ms!=draw_stop_))){fail();return;}
                ++edges_;
            }
        }else if(r.flow_sequence!=prev_.flow_sequence){fail();return;}
        prev_=r;prev_seq_=seq;
        if(r.mono_ms>=stop_){done_=true;valid_=edges_==(draw_start_?2u:0u);last_seq_=seq;}
    }
    bool valid()const{return done_&&valid_;}
    uint64_t first_seq()const{return first_seq_;}
    uint64_t last_seq()const{return last_seq_;}
    uint32_t revision()const{return revision_;}
private:
    void fail(){done_=true;valid_=false;}
    uint64_t start_,stop_,draw_start_,draw_stop_,prev_seq_=0,first_seq_=0,last_seq_=0;
    unsigned edges_=0;uint32_t revision_=0;
    bool begun_=false,have_=false,done_=false,valid_=false;ArchiveRecord prev_{};
};
}
