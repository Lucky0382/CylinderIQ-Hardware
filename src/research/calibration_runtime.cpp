#include "calibration_runtime.hpp"
#include "calibration_session.hpp"
#include "recovery_profile.hpp"
#include "fusion_candidate.hpp"
#include "draw_energy_runtime.hpp"
#include "energy_budget.hpp"
#include "meter_archive.hpp"
#include "tap_raw_archive.hpp"
#include "flow_correlation_runtime.hpp"
#include "tap_event_store.hpp"
#include "clock_archive.hpp"
#include "archive_runtime.hpp"
#include "diagnostics.hpp"
#include "nvs.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <memory>
#include <new>
#include <cstdio>
namespace ciq {
namespace {
constexpr const char* partition="iq_events",*ns="iq_cal_v2";
struct Session {CalibrationLock lock{};CalibrationTruth truth{};RecoveryEvidence recovery{};FusionRecord fusion{};bool measured=false,recovery_known=false,fusion_known=false;};
Session* sessions=nullptr;
unsigned count=0;
bool storage_ok=false;
esp_err_t storage_error=ESP_ERR_INVALID_STATE;
SemaphoreHandle_t mutex=nullptr;
struct Guard {Guard(){xSemaphoreTake(mutex,portMAX_DELAY);}~Guard(){xSemaphoreGive(mutex);}};
void key(char (&out)[12],char prefix,unsigned i){std::snprintf(out,sizeof(out),"%c%03u",prefix,i);}
bool fields(const cJSON* o,const char* const* keys,unsigned n){
    if(!cJSON_IsObject(o)||n>31)return false;
    uint32_t seen=0;
    for(auto* j=o->child;j;j=j->next){unsigned i=0;while(i<n&&(!j->string||std::strcmp(j->string,keys[i])))++i;
        if(i==n||(seen&(1u<<i)))return false;
        seen|=1u<<i;}
    return seen==((1u<<n)-1);
}
const cJSON* field(const cJSON* o,const char* k){return cJSON_GetObjectItemCaseSensitive(o,k);}
bool u64(const cJSON* o,const char* k,uint64_t& v){
    const auto* x=field(o,k);if(!cJSON_IsString(x)||!x->valuestring[0])return false;
    uint64_t n=0;for(const char* p=x->valuestring;*p;++p){if(*p<'0'||*p>'9'||n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;n=n*10+unsigned(*p-'0');}
    v=n;return true;
}
bool integer(const cJSON* o,const char* k,int32_t& v,int32_t lo,int32_t hi){
    const auto* x=field(o,k);if(!cJSON_IsNumber(x)||!std::isfinite(x->valuedouble)||x->valuedouble<lo||x->valuedouble>hi||std::floor(x->valuedouble)!=x->valuedouble)return false;
    v=int32_t(x->valuedouble);return true;
}
bool boolean(const cJSON* o,const char* k,bool& b){const auto* x=field(o,k);if(!cJSON_IsBool(x))return false;b=cJSON_IsTrue(x);return true;}
bool hex(const char* s,uint8_t* out,size_t n){
    if(!s||std::strlen(s)!=n*2)return false;
    auto nib=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    for(size_t i=0;i<n;++i){int a=nib(s[i*2]),b=nib(s[i*2+1]);if(a<0||b<0)return false;out[i]=uint8_t(a*16+b);}return true;
}
bool hex_field(const cJSON* o,const char* k,uint8_t* out,size_t n){const auto* x=field(o,k);return cJSON_IsString(x)&&hex(x->valuestring,out,n);}
bool completed(const CalibrationLock& l){uint64_t a=0,b=0;return tap_event_completed(l.origin.ieee,l.origin.boot,l.origin.id,a,b)&&a==l.start_leaf_ms&&b==l.stop_leaf_ms;}
esp_err_t write(char prefix,unsigned i,const uint8_t* bytes,size_t n){
    nvs_stats_t stats{};auto e=nvs_get_stats(partition,&stats);if(e!=ESP_OK)return e;
    if(stats.free_entries<512)return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    nvs_handle_t h;e=nvs_open_from_partition(partition,ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    char k[12];key(k,prefix,i);e=nvs_set_blob(h,k,bytes,n);if(e==ESP_OK)e=nvs_commit(h);nvs_close(h);return e;
}
esp_err_t load(){
    // v1 was a foundation only; refuse to silently supersede existing legacy trials.
    nvs_handle_t legacy;auto e=nvs_open("ciq_research",NVS_READONLY,&legacy);
    if(e==ESP_OK){size_t n=0;e=nvs_get_blob(legacy,"outlet_v1",nullptr,&n);nvs_close(legacy);if(e==ESP_OK)return ESP_ERR_INVALID_STATE;if(e!=ESP_ERR_NVS_NOT_FOUND)return e;}
    else if(e!=ESP_ERR_NVS_NOT_FOUND)return e;
    nvs_handle_t h;e=nvs_open_from_partition(partition,ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    bool gap=false;
    for(unsigned i=0;i<outlet_trial_capacity;++i){
        char k[12];key(k,'l',i);CalibrationBytes b{};size_t len=b.size();
        e=nvs_get_blob(h,k,b.data(),&len);
        if(e==ESP_ERR_NVS_NOT_FOUND){
            gap=true;key(k,'m',i);size_t m=0;e=nvs_get_blob(h,k,nullptr,&m);
            if(e!=ESP_ERR_NVS_NOT_FOUND){nvs_close(h);return ESP_ERR_INVALID_CRC;}
            key(k,'r',i);e=nvs_get_blob(h,k,nullptr,&m);
            if(e!=ESP_ERR_NVS_NOT_FOUND){nvs_close(h);return ESP_ERR_INVALID_CRC;}
            key(k,'f',i);e=nvs_get_blob(h,k,nullptr,&m);
            if(e!=ESP_ERR_NVS_NOT_FOUND){nvs_close(h);return ESP_ERR_INVALID_CRC;}continue;
        }
        auto& s=sessions[i];if(e!=ESP_OK||gap||!decode_calibration(b.data(),len,s.lock)||s.lock.trial.event_id!=i+1){nvs_close(h);return ESP_ERR_INVALID_CRC;}
        for(unsigned j=0;j<i;++j)if(same_origin(s.lock.origin,sessions[j].lock.origin)||!compatible_mapping(s.lock,sessions[j].lock)){nvs_close(h);return ESP_ERR_INVALID_CRC;}
        key(k,'m',i);TruthBytes m{};len=m.size();e=nvs_get_blob(h,k,m.data(),&len);
        if(e==ESP_OK){if(!decode_truth(m.data(),len,uint32_t(outlet_get(b.data()+152,4)),s.truth)){nvs_close(h);return ESP_ERR_INVALID_CRC;}s.measured=true;}
        else if(e!=ESP_ERR_NVS_NOT_FOUND){nvs_close(h);return e;}
        key(k,'r',i);RecoveryBytes rb{};len=rb.size();e=nvs_get_blob(h,k,rb.data(),&len);
        if(e==ESP_OK){
            if(!s.measured||!training_eligible(measured_trial(s.lock,s.truth))||
               !decode_recovery(rb.data(),len,uint32_t(outlet_get(b.data()+152,4)),s.recovery)){nvs_close(h);return ESP_ERR_INVALID_CRC;}
            s.recovery_known=true;
        }else if(e!=ESP_ERR_NVS_NOT_FOUND){nvs_close(h);return e;}
        key(k,'f',i);FusionBytes fb{};len=fb.size();e=nvs_get_blob(h,k,fb.data(),&len);
        if(e==ESP_OK){
            if(s.lock.trial.use!=TrialUse::holdout||!decode_fusion(fb.data(),len,uint32_t(outlet_get(b.data()+152,4)),s.fusion)||
               (s.fusion.training_mask>>i)!=0){nvs_close(h);return ESP_ERR_INVALID_CRC;}
            for(unsigned j=0;j<i;++j)if((s.fusion.training_mask&(uint64_t(1)<<j))&&(!sessions[j].measured||!sessions[j].recovery_known)){
                nvs_close(h);return ESP_ERR_INVALID_CRC;
            }
            s.fusion_known=true;
        }else if(e!=ESP_ERR_NVS_NOT_FOUND){nvs_close(h);return e;}
        ++count;
    }
    nvs_close(h);return ESP_OK;
}
cJSON* row(unsigned i){
    const auto& s=sessions[i];const auto& l=s.lock;const auto& t=l.trial;auto* o=cJSON_CreateObject();if(!o)return nullptr;
    char ieee[17],rom[17],boot[33];ciqdiag::hex(l.origin.ieee.data(),8,ieee);ciqdiag::hex(l.rom.data(),8,rom);ciqdiag::hex(t.boot.data(),16,boot);
    cJSON_AddNumberToObject(o,"session_id",i+1);cJSON_AddStringToObject(o,"ieee_wire",ieee);cJSON_AddStringToObject(o,"rom",rom);
    cJSON_AddStringToObject(o,"s3_boot",boot);ciqdiag::add_u64(o,"leaf_boot",l.origin.boot);ciqdiag::add_u64(o,"event_id",l.origin.id);
    ciqdiag::add_u64(o,"outlet_id",t.outlet_id);cJSON_AddNumberToObject(o,"context_revision",t.config_revision);
    cJSON_AddNumberToObject(o,"path",uint8_t(t.path));cJSON_AddNumberToObject(o,"use",uint8_t(t.use));
    ciqdiag::add_u64(o,"start_ms",t.start_ms);ciqdiag::add_u64(o,"arrival_ms",t.arrival_ms);ciqdiag::add_u64(o,"stop_ms",t.stop_ms);
    ciqdiag::add_u64(o,"start_leaf_ms",l.start_leaf_ms);ciqdiag::add_u64(o,"arrival_leaf_ms",l.arrival_leaf_ms);ciqdiag::add_u64(o,"stop_leaf_ms",l.stop_leaf_ms);
    cJSON_AddNumberToObject(o,"initial_mc",t.initial_mc);cJSON_AddNumberToObject(o,"source_mc",t.source_mc);cJSON_AddNumberToObject(o,"threshold_mc",t.threshold_mc);
    cJSON_AddBoolToObject(o,"constant_flow_operator",t.constant_flow);cJSON_AddBoolToObject(o,"isolated_path_operator",t.isolated_path);
    cJSON_AddNumberToObject(o,"uncertainty_ms",l.uncertainty_ms);cJSON_AddBoolToObject(o,"event_completed",completed(l));
    cJSON_AddStringToObject(o,"feature_provenance","operator_selected");
    cJSON_AddBoolToObject(o,"measured",s.measured);cJSON_AddNumberToObject(o,"training_count_at_lock",l.training_count);
    if(l.predicted_ml){cJSON_AddNumberToObject(o,"locked_prediction_ml",l.predicted_ml);cJSON_AddNumberToObject(o,"locked_rate_milli_lpm",l.predicted_rate_milli_lpm);}
    else {cJSON_AddNullToObject(o,"locked_prediction_ml");cJSON_AddNullToObject(o,"locked_rate_milli_lpm");}
    if(s.measured){cJSON_AddNumberToObject(o,"measured_total_ml",s.truth.total_ml);if(s.truth.threshold_ml)cJSON_AddNumberToObject(o,"measured_threshold_ml",s.truth.threshold_ml);else cJSON_AddNullToObject(o,"measured_threshold_ml");}
    else {cJSON_AddNullToObject(o,"measured_total_ml");cJSON_AddNullToObject(o,"measured_threshold_ml");}
    cJSON_AddBoolToObject(o,"training_eligible",s.measured&&completed(l)&&training_eligible(measured_trial(l,s.truth)));
    if(s.recovery_known){
        const auto& e=s.recovery;auto* r=cJSON_AddObjectToObject(o,"recovery");
        if(r){
            cJSON_AddNumberToObject(r,"tau_ms",e.tau_ms);cJSON_AddNumberToObject(r,"r2_ppm",e.r2_ppm);cJSON_AddNumberToObject(r,"samples",e.samples);
            cJSON_AddNumberToObject(r,"ambient_mc",e.ambient_mc);cJSON_AddNumberToObject(r,"start_mc",e.start_mc);cJSON_AddNumberToObject(r,"end_mc",e.end_mc);
            ciqdiag::add_u64(r,"first_leaf_ms",e.first_leaf_ms);ciqdiag::add_u64(r,"last_leaf_ms",e.last_leaf_ms);
            ciqdiag::add_u64(r,"first_sample_seq",e.first_sample_seq);ciqdiag::add_u64(r,"last_sample_seq",e.last_sample_seq);
            ciqdiag::add_u64(r,"flow_start_ms",e.flow_start_ms);ciqdiag::add_u64(r,"flow_stop_ms",e.flow_stop_ms);
            ciqdiag::add_u64(r,"flow_start_seq",e.flow_start_seq);ciqdiag::add_u64(r,"flow_stop_seq",e.flow_stop_seq);
            ciqdiag::add_u64(r,"model_first_seq",e.model_first_seq);ciqdiag::add_u64(r,"model_last_seq",e.model_last_seq);
            cJSON_AddNumberToObject(r,"sensor_revision",e.sensor_revision);
        }
        RecoveryAggregate aggregate;
        for(unsigned j=0;j<count;++j){
            const auto& q=sessions[j];const auto& u=q.lock.trial;
            if(!q.recovery_known||!completed(q.lock)||u.outlet_id!=t.outlet_id||u.path!=t.path||u.config_revision!=t.config_revision||
               u.threshold_mc!=t.threshold_mc||q.lock.origin.ieee!=l.origin.ieee||q.lock.rom!=l.rom||
               q.recovery.sensor_revision!=e.sensor_revision||std::abs(q.recovery.ambient_mc-e.ambient_mc)>3000||
               std::abs(q.recovery.start_mc-e.start_mc)>3000)continue;
            aggregate.add(q.recovery.tau_ms);
        }
        const auto summary=aggregate.result();auto* p=cJSON_AddObjectToObject(o,"recovery_profile");
        if(p){cJSON_AddNumberToObject(p,"count",summary.count);cJSON_AddBoolToObject(p,"valid",summary.valid);
            if(summary.count){cJSON_AddNumberToObject(p,"median_tau_ms",summary.median_ms);cJSON_AddNumberToObject(p,"min_tau_ms",summary.min_ms);cJSON_AddNumberToObject(p,"max_tau_ms",summary.max_ms);}}
    }else cJSON_AddNullToObject(o,"recovery");
    if(s.fusion_known){
        const auto& f=s.fusion;auto* x=cJSON_AddObjectToObject(o,"fusion");
        if(x){
            cJSON_AddNumberToObject(x,"model_version",1);cJSON_AddNumberToObject(x,"min_ml",f.min_ml);
            cJSON_AddNumberToObject(x,"estimate_ml",f.estimate_ml);cJSON_AddNumberToObject(x,"max_ml",f.max_ml);
            cJSON_AddNumberToObject(x,"rate_milli_lpm",f.rate_milli_lpm);cJSON_AddNumberToObject(x,"tau_ms",f.tau_ms);
            cJSON_AddNumberToObject(x,"profile_tau_ms",f.profile_tau_ms);cJSON_AddNumberToObject(x,"sensor_revision",f.sensor_revision);
            cJSON_AddNumberToObject(x,"ambient_mc_operator",f.ambient_mc);cJSON_AddNumberToObject(x,"initial_mc_raw",f.initial_mc);
            cJSON_AddNumberToObject(x,"recovery_start_mc",f.recovery_start_mc);ciqdiag::add_u64(x,"training_mask",f.training_mask);
            ciqdiag::add_u64(x,"transit_lo_ms",f.transit_lo);ciqdiag::add_u64(x,"transit_hi_ms",f.transit_hi);
            ciqdiag::add_u64(x,"flow_start_ms",f.flow_start);ciqdiag::add_u64(x,"flow_stop_ms",f.flow_stop);
            ciqdiag::add_u64(x,"arrival_first_seq",f.arrival_first_seq);ciqdiag::add_u64(x,"arrival_last_seq",f.arrival_last_seq);
            ciqdiag::add_u64(x,"recovery_first_seq",f.recovery_first_seq);ciqdiag::add_u64(x,"recovery_last_seq",f.recovery_last_seq);
            ciqdiag::add_u64(x,"model_first_seq",f.model_first_seq);ciqdiag::add_u64(x,"model_last_seq",f.model_last_seq);
            bool usable=completed(l);auto* ids=cJSON_AddArrayToObject(x,"training_session_ids");
            for(unsigned j=0;j<i;++j)if(f.training_mask&(uint64_t(1)<<j)){
                if(ids)cJSON_AddItemToArray(ids,cJSON_CreateNumber(j+1));
                if(!completed(sessions[j].lock))usable=false;
            }
            cJSON_AddBoolToObject(x,"eligible_for_validation",usable);
            if(s.measured&&usable)cJSON_AddNumberToObject(x,"signed_error_ml",int64_t(f.estimate_ml)-int64_t(s.truth.total_ml));
            else cJSON_AddNullToObject(x,"signed_error_ml");
        }
    }else cJSON_AddNullToObject(o,"fusion");
    return o;
}
cJSON* error(int& status,int code,const char* message){status=code;auto* o=cJSON_CreateObject();if(o)cJSON_AddStringToObject(o,"error",message);return o;}
}
void calibration_init(){
    mutex=xSemaphoreCreateMutex();if(!mutex)return;
    auto* mem=heap_caps_malloc(sizeof(Session)*outlet_trial_capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!mem){storage_error=ESP_ERR_NO_MEM;return;}
    sessions=static_cast<Session*>(mem);for(unsigned i=0;i<outlet_trial_capacity;++i)new(sessions+i) Session{};
    storage_error=load();storage_ok=storage_error==ESP_OK;
}
cJSON* calibration_request(const cJSON* body,bool truth,int& status){
    if(!mutex||!sessions)return error(status,503,"calibration unavailable");
    Guard guard;if(!storage_ok)return error(status,503,"calibration storage locked");
    if(truth){
        const char* keys[]={"session_id","total_ml","threshold_ml"};
        int32_t index=0,total=0,threshold=0;
        if(!fields(body,keys,3)||!integer(body,"session_id",index,1,int32_t(count))||!integer(body,"total_ml",total,1,100000)||!integer(body,"threshold_ml",threshold,0,total))return error(status,400,"invalid measured volume");
        auto& s=sessions[index-1];CalibrationTruth m{uint32_t(total),uint32_t(threshold)};
        if(s.measured){if(s.truth.total_ml!=m.total_ml||s.truth.threshold_ml!=m.threshold_ml)return error(status,409,"measurement already locked");status=200;return row(index-1);}
        if(!completed(s.lock))return error(status,409,"event not completed or invalidated");
        CalibrationBytes b;if(!encode_calibration(s.lock,b))return error(status,503,"invalid stored lock");
        const auto bytes=encode_truth(m,uint32_t(outlet_get(b.data()+152,4)));
        storage_error=write('m',unsigned(index-1),bytes.data(),bytes.size());if(storage_error!=ESP_OK){storage_ok=false;return error(status,503,"measurement commit failed");}
        s.truth=m;s.measured=true;status=200;return row(index-1);
    }
    const char* keys[]={"ieee_wire","rom","leaf_boot","event_id","outlet_id","context_revision","path","use","arrival_leaf_ms","initial_mc","source_mc","threshold_mc","constant_flow","isolated_path"};
    CalibrationLock l;auto& t=l.trial;int32_t rev=0,path=0,use=0;
    if(!fields(body,keys,14)||!hex_field(body,"ieee_wire",l.origin.ieee.data(),8)||!valid_ieee(l.origin.ieee)||
       !hex_field(body,"rom",l.rom.data(),8)||!tapiq::wire_rom_valid(l.rom)||!u64(body,"leaf_boot",l.origin.boot)||!l.origin.boot||
       !u64(body,"event_id",l.origin.id)||!l.origin.id||!u64(body,"outlet_id",t.outlet_id)||!t.outlet_id||
       !integer(body,"context_revision",rev,1,INT32_MAX)||!integer(body,"path",path,0,1)||!integer(body,"use",use,0,2)||
       !u64(body,"arrival_leaf_ms",l.arrival_leaf_ms)||!integer(body,"initial_mc",t.initial_mc,-55000,125000)||
       !integer(body,"source_mc",t.source_mc,-55000,125000)||!integer(body,"threshold_mc",t.threshold_mc,-55000,125000)||
       !boolean(body,"constant_flow",t.constant_flow)||!boolean(body,"isolated_path",t.isolated_path))return error(status,400,"invalid calibration features");
    t.config_revision=uint32_t(rev);t.path=static_cast<OutletPath>(path);t.use=static_cast<TrialUse>(use);
    for(unsigned i=0;i<count;++i){
        const auto& old=sessions[i].lock;
        if(same_origin(l.origin,old.origin)){
            const auto& p=old.trial;
            if(l.rom!=old.rom||t.outlet_id!=p.outlet_id||t.config_revision!=p.config_revision||t.path!=p.path||t.use!=p.use||
               l.arrival_leaf_ms!=old.arrival_leaf_ms||t.initial_mc!=p.initial_mc||t.source_mc!=p.source_mc||t.threshold_mc!=p.threshold_mc||
               t.constant_flow!=p.constant_flow||t.isolated_path!=p.isolated_path)return error(status,409,"event already locked with different features");
            status=200;return row(i);
        }
        if(!compatible_mapping(l,old))return error(status,409,"outlet sensor mapping conflict");
    }
    if(count==outlet_trial_capacity)return error(status,409,"calibration journal full");
    if(!tap_event_completed(l.origin.ieee,l.origin.boot,l.origin.id,l.start_leaf_ms,l.stop_leaf_ms)||
       l.arrival_leaf_ms<=l.start_leaf_ms||l.arrival_leaf_ms>l.stop_leaf_ms)return error(status,409,"completed event and arrival required");
    const auto info=archive_info();if(!hex(info.boot_id,t.boot.data(),16))return error(status,503,"S3 archive unavailable");
    char ieee[17];ciqdiag::hex(l.origin.ieee.data(),8,ieee);
    const auto a=clock_align(info.boot_id,ieee,l.origin.boot,l.start_leaf_ms);
    const auto b=clock_align(info.boot_id,ieee,l.origin.boot,l.arrival_leaf_ms);
    const auto c=clock_align(info.boot_id,ieee,l.origin.boot,l.stop_leaf_ms);
    if(a.quality!=AlignmentQuality::valid||b.quality!=AlignmentQuality::valid||c.quality!=AlignmentQuality::valid||
       a.max_s3_ms>=b.min_s3_ms||(l.arrival_leaf_ms!=l.stop_leaf_ms&&b.max_s3_ms>c.min_s3_ms))return error(status,409,"clock evidence insufficient");
    t.start_ms=a.estimate_s3_ms;t.arrival_ms=b.estimate_s3_ms;t.stop_ms=l.arrival_leaf_ms==l.stop_leaf_ms?t.arrival_ms:c.estimate_s3_ms;
    t.aligned=true;t.event_id=count+1;l.uncertainty_ms=uint32_t(std::max({a.uncertainty_ms,b.uncertainty_ms,c.uncertainty_ms}));
    if(t.use==TrialUse::holdout){
        std::unique_ptr<OutletLedger> training(new(std::nothrow) OutletLedger);if(!training)return error(status,503,"training allocation failed");
        for(unsigned i=0;i<count;++i){const auto& s=sessions[i];if(s.measured&&completed(s.lock)){
            auto measured=measured_trial(s.lock,s.truth);if(training_eligible(measured))training->append(measured);
        }}
        OutletObservation o;o.outlet_id=t.outlet_id;o.config_revision=t.config_revision;o.path=t.path;o.transit_ms=t.arrival_ms-t.start_ms;
        o.initial_mc=t.initial_mc;o.source_mc=t.source_mc;o.threshold_mc=t.threshold_mc;o.isolated_path=t.isolated_path;o.aligned=true;
        const auto p=predict_outlet(*training,o);l.training_count=p.training_count;
        if(p.valid&&t.constant_flow){
            const double ml=p.lpm*double(t.stop_ms-t.start_ms)/60.0;
            if(ml>=1&&ml<=100000&&p.lpm>0&&p.lpm<=1000){l.predicted_ml=uint32_t(std::lround(ml));l.predicted_rate_milli_lpm=uint32_t(std::lround(p.lpm*1000));}
        }
    }
    CalibrationBytes bytes;if(!encode_calibration(l,bytes))return error(status,400,"invalid locked trial");
    if(!completed(l))return error(status,409,"event invalidated");
    storage_error=write('l',count,bytes.data(),bytes.size());if(storage_error!=ESP_OK){storage_ok=false;return error(status,503,"prediction lock commit failed");}
    sessions[count].lock=l;status=200;return row(count++);
}
cJSON* recovery_request(const cJSON* body,int& status){
    if(!mutex||!sessions)return error(status,503,"calibration unavailable");
    Guard guard;if(!storage_ok)return error(status,503,"calibration storage locked");
    const char* keys[]={"session_id","ambient_mc"};int32_t index=0,ambient=0;
    if(!fields(body,keys,2)||!integer(body,"session_id",index,1,int32_t(count))||
       !integer(body,"ambient_mc",ambient,-55000,125000))return error(status,400,"invalid recovery request");
    auto& s=sessions[index-1];const auto& l=s.lock;const auto& t=l.trial;
    if(s.recovery_known){if(s.recovery.ambient_mc!=ambient)return error(status,409,"recovery already locked");status=200;return row(index-1);}
    if(!s.measured||!training_eligible(measured_trial(l,s.truth))||!completed(l))return error(status,409,"measured eligible training event required");
    const auto info=archive_info();char boot[33],ieee[17];ciqdiag::hex(t.boot.data(),16,boot);ciqdiag::hex(l.origin.ieee.data(),8,ieee);
    if(!info.available||std::strcmp(info.boot_id,boot))return error(status,409,"original S3 archive unavailable");
    const auto scan=tap_thermal_scan(l.origin.ieee,l.rom,l.origin.boot,l.start_leaf_ms,l.stop_leaf_ms,t.path,double(t.threshold_mc)/1000,double(ambient)/1000);
    if(!scan.available||!scan.complete_scan||scan.latest_leaf_ms<l.stop_leaf_ms||scan.latest_leaf_ms-l.stop_leaf_ms<thermal_cooling_window_ms||
       scan.arrival.quality!=ThermalQuality::valid||l.arrival_leaf_ms<scan.arrival.lower_ms||l.arrival_leaf_ms>scan.arrival.upper_ms||
       std::fabs(scan.arrival.initial_c-double(t.initial_mc)/1000)>2.0||scan.cooling.quality!=ThermalQuality::valid)
        return error(status,409,"incomplete or incompatible thermal evidence");
    const auto a=clock_align(boot,ieee,l.origin.boot,l.start_leaf_ms);
    const auto b=clock_align(boot,ieee,l.origin.boot,l.stop_leaf_ms);
    const auto end=clock_align(boot,ieee,l.origin.boot,l.stop_leaf_ms+thermal_cooling_window_ms);
    if(a.quality!=AlignmentQuality::valid||b.quality!=AlignmentQuality::valid||end.quality!=AlignmentQuality::valid)
        return error(status,409,"clock evidence insufficient");
    const auto f=correlate_mains(boot,a.estimate_s3_ms,b.estimate_s3_ms,end.max_s3_ms);
    if(f.quality!=FlowQuality::matched)return error(status,409,flow_quality(f.quality));
    const auto& c=scan.cooling;RecoveryEvidence e;
    CalibrationBytes lock;if(!encode_calibration(l,lock))return error(status,503,"invalid stored lock");
    e.lock_crc=uint32_t(outlet_get(lock.data()+152,4));e.tau_ms=uint32_t(std::lround(c.tau_s*1000));e.r2_ppm=uint32_t(std::lround(c.r2*1000000));e.samples=c.count;
    e.ambient_mc=ambient;e.start_mc=int32_t(std::lround(c.start_c*1000));e.end_mc=int32_t(std::lround(c.end_c*1000));
    e.first_leaf_ms=c.first_ms;e.last_leaf_ms=c.last_ms;e.first_sample_seq=c.first_seq;e.last_sample_seq=c.last_seq;
    e.flow_start_ms=f.start_ms;e.flow_stop_ms=f.stop_ms;e.flow_start_seq=f.start_seq;e.flow_stop_seq=f.stop_seq;
    e.model_first_seq=f.first_archive_seq;e.model_last_seq=f.last_archive_seq;e.sensor_revision=f.sensor_revision;
    RecoveryBytes bytes;if(!encode_recovery(e,bytes))return error(status,409,"invalid recovery evidence");
    if(!completed(l))return error(status,409,"event invalidated");
    storage_error=write('r',unsigned(index-1),bytes.data(),bytes.size());
    if(storage_error!=ESP_OK){storage_ok=false;return error(status,503,"recovery commit failed");}
    s.recovery=e;s.recovery_known=true;status=200;return row(index-1);
}
cJSON* fusion_request(const cJSON* body,int& status){
    if(!mutex||!sessions)return error(status,503,"calibration unavailable");
    Guard guard;if(!storage_ok)return error(status,503,"calibration storage locked");
    const char* keys[]={"session_id","ambient_mc"};int32_t index=0,ambient=0;
    if(!fields(body,keys,2)||!integer(body,"session_id",index,1,int32_t(count))||
       !integer(body,"ambient_mc",ambient,-55000,125000))return error(status,400,"invalid fusion request");
    auto& s=sessions[index-1];const auto& l=s.lock;const auto& t=l.trial;
    if(s.fusion_known){if(s.fusion.ambient_mc!=ambient)return error(status,409,"fusion already locked");status=200;return row(index-1);}
    if(s.measured||t.use!=TrialUse::holdout||!t.isolated_path||!t.constant_flow||!completed(l))
        return error(status,409,"unmeasured completed isolated constant-flow holdout required");
    const auto info=archive_info();char boot[33],ieee[17];ciqdiag::hex(t.boot.data(),16,boot);ciqdiag::hex(l.origin.ieee.data(),8,ieee);
    if(!info.available||std::strcmp(info.boot_id,boot))return error(status,409,"original S3 archive unavailable");
    const auto scan=tap_thermal_scan(l.origin.ieee,l.rom,l.origin.boot,l.start_leaf_ms,l.stop_leaf_ms,t.path,double(t.threshold_mc)/1000,double(ambient)/1000);
    if(!scan.available||!scan.complete_scan||scan.latest_leaf_ms<l.stop_leaf_ms||scan.latest_leaf_ms-l.stop_leaf_ms<thermal_cooling_window_ms||
       scan.arrival.quality!=ThermalQuality::valid||l.arrival_leaf_ms<scan.arrival.lower_ms||l.arrival_leaf_ms>scan.arrival.upper_ms||
       std::fabs(scan.arrival.initial_c-double(t.initial_mc)/1000)>2||scan.cooling.quality!=ThermalQuality::valid)
        return error(status,409,"incomplete or incompatible thermal evidence");
    const auto a=clock_align(boot,ieee,l.origin.boot,l.start_leaf_ms);
    const auto b=clock_align(boot,ieee,l.origin.boot,l.stop_leaf_ms);
    const auto lo=clock_align(boot,ieee,l.origin.boot,scan.arrival.lower_ms);
    const auto hi=clock_align(boot,ieee,l.origin.boot,scan.arrival.upper_ms);
    const auto end=clock_align(boot,ieee,l.origin.boot,l.stop_leaf_ms+thermal_cooling_window_ms);
    if(a.quality!=AlignmentQuality::valid||b.quality!=AlignmentQuality::valid||lo.quality!=AlignmentQuality::valid||
       hi.quality!=AlignmentQuality::valid||end.quality!=AlignmentQuality::valid||lo.min_s3_ms<=a.max_s3_ms||
       hi.max_s3_ms<lo.min_s3_ms||hi.max_s3_ms>b.min_s3_ms)return error(status,409,"clock or threshold bounds insufficient");
    const auto f=correlate_mains(boot,a.estimate_s3_ms,b.estimate_s3_ms,end.max_s3_ms);
    if(f.quality!=FlowQuality::matched)return error(status,409,flow_quality(f.quality));
    if(lo.min_s3_ms<=f.start_ms||hi.max_s3_ms>f.stop_ms)return error(status,409,"arrival outside physical flow interval");
    const int32_t initial=int32_t(std::lround(scan.arrival.initial_c*1000)),recovery_start=int32_t(std::lround(scan.cooling.start_c*1000));
    std::unique_ptr<OutletLedger> training(new(std::nothrow) OutletLedger);if(!training)return error(status,503,"training allocation failed");
    RecoveryAggregate profile;uint64_t mask=0;
    for(unsigned j=0;j<unsigned(index-1);++j){
        const auto& q=sessions[j];const auto& u=q.lock.trial;
        if(!q.measured||!q.recovery_known||!completed(q.lock)||!training_eligible(measured_trial(q.lock,q.truth))||
           u.outlet_id!=t.outlet_id||u.path!=t.path||u.config_revision!=t.config_revision||u.threshold_mc!=t.threshold_mc||
           q.lock.origin.ieee!=l.origin.ieee||q.lock.rom!=l.rom||q.recovery.sensor_revision!=f.sensor_revision||
           std::abs(u.initial_mc-initial)>2000||std::abs(u.source_mc-t.source_mc)>3000||
           std::abs(q.recovery.ambient_mc-ambient)>3000||std::abs(q.recovery.start_mc-recovery_start)>3000)continue;
        // Do not use a training draw which occurred later on the same boot.
        if(u.boot==t.boot&&u.stop_ms>=t.start_ms)continue;
        if(training->append(measured_trial(q.lock,q.truth))){profile.add(q.recovery.tau_ms);mask|=uint64_t(1)<<j;}
    }
    const auto learned=profile.result();const auto tau=uint32_t(std::lround(scan.cooling.tau_s*1000));
    if(!learned.valid||uint64_t(tau>learned.median_ms?tau-learned.median_ms:learned.median_ms-tau)*100>uint64_t(learned.median_ms)*30)
        return error(status,409,"recovery profile insufficient or incompatible");
    OutletObservation o;o.outlet_id=t.outlet_id;o.config_revision=t.config_revision;o.path=t.path;o.initial_mc=initial;
    o.source_mc=t.source_mc;o.threshold_mc=t.threshold_mc;o.isolated_path=true;o.aligned=true;
    const FusionInput input{lo.min_s3_ms-a.max_s3_ms,hi.max_s3_ms-a.min_s3_ms,f.stop_ms-f.start_ms};
    const auto estimate=fusion_estimate(*training,o,input);
    if(!estimate.valid)return error(status,409,"transit bounds outside measured model envelope");
    FusionRecord r;CalibrationBytes lock;if(!encode_calibration(l,lock))return error(status,503,"invalid stored lock");
    r.lock_crc=uint32_t(outlet_get(lock.data()+152,4));r.min_ml=estimate.min_ml;r.estimate_ml=estimate.estimate_ml;r.max_ml=estimate.max_ml;r.rate_milli_lpm=estimate.rate_milli_lpm;
    r.tau_ms=tau;r.profile_tau_ms=learned.median_ms;r.sensor_revision=f.sensor_revision;r.ambient_mc=ambient;r.initial_mc=initial;r.recovery_start_mc=recovery_start;
    r.training_mask=mask;r.transit_lo=input.transit_lo;r.transit_hi=input.transit_hi;r.flow_start=f.start_ms;r.flow_stop=f.stop_ms;
    r.arrival_first_seq=scan.arrival.first_seq;r.arrival_last_seq=scan.arrival.last_seq;r.recovery_first_seq=scan.cooling.first_seq;r.recovery_last_seq=scan.cooling.last_seq;
    r.model_first_seq=f.first_archive_seq;r.model_last_seq=f.last_archive_seq;
    FusionBytes bytes;if(!encode_fusion(r,bytes))return error(status,409,"invalid fusion evidence");
    if(!completed(l))return error(status,409,"event invalidated");
    for(unsigned j=0;j<unsigned(index-1);++j)if((mask&(uint64_t(1)<<j))&&!completed(sessions[j].lock))return error(status,409,"training invalidated");
    storage_error=write('f',unsigned(index-1),bytes.data(),bytes.size());
    if(storage_error!=ESP_OK){storage_ok=false;return error(status,503,"fusion commit failed");}
    s.fusion=r;s.fusion_known=true;status=200;return row(index-1);
}
cJSON* energy_request(const cJSON* body,int& status){
    if(!mutex||!sessions)return error(status,503,"calibration unavailable");
    Guard guard;if(!storage_ok)return error(status,503,"calibration storage locked");
    const char* keys[]={"session_id","upstream_threshold_mc"};int32_t index=0,threshold=0;
    if(!fields(body,keys,2)||!integer(body,"session_id",index,1,int32_t(count))||
       !integer(body,"upstream_threshold_mc",threshold,-55000,125000))return error(status,400,"invalid energy request");
    const auto& s=sessions[index-1];const auto& l=s.lock;const auto& t=l.trial;const auto& f=s.fusion;
    if(!s.fusion_known||t.path!=OutletPath::hot||!completed(l))return error(status,409,"completed hot-path fusion holdout required");
    for(unsigned j=0;j<unsigned(index-1);++j)if((f.training_mask&(uint64_t(1)<<j))&&!completed(sessions[j].lock))
        return error(status,409,"training invalidated");
    const auto info=archive_info();char boot[33],ieee[17];ciqdiag::hex(t.boot.data(),16,boot);ciqdiag::hex(l.origin.ieee.data(),8,ieee);
    if(!info.available||std::strcmp(info.boot_id,boot))return error(status,409,"original S3 archive unavailable");
    const auto evidence=draw_evidence(boot,f.flow_start,f.flow_stop,f.sensor_revision,double(threshold)/1000,
        double(f.min_ml)/1000,double(f.estimate_ml)/1000,double(f.max_ml)/1000);
    if(!evidence.complete)return error(status,409,"model archive scan unavailable or interrupted");
    const auto scan=tap_thermal_scan(l.origin.ieee,l.rom,l.origin.boot,l.start_leaf_ms,l.stop_leaf_ms,t.path,double(t.threshold_mc)/1000,double(f.ambient_mc)/1000);
    TransitBracket transit{};uint64_t downstream_lo=0,downstream_hi=0;
    if(scan.complete_scan&&scan.arrival.quality==ThermalQuality::valid&&scan.arrival.first_seq==f.arrival_first_seq&&scan.arrival.last_seq==f.arrival_last_seq){
        const auto a=clock_align(boot,ieee,l.origin.boot,scan.arrival.lower_ms);
        const auto b=clock_align(boot,ieee,l.origin.boot,scan.arrival.upper_ms);
        if(a.quality==AlignmentQuality::valid&&b.quality==AlignmentQuality::valid){
            downstream_lo=a.min_s3_ms;downstream_hi=b.max_s3_ms;
            transit=propagation(evidence.source,downstream_lo,downstream_hi);
        }
    }
    if(!completed(l))return error(status,409,"event invalidated");
    for(unsigned j=0;j<unsigned(index-1);++j)if((f.training_mask&(uint64_t(1)<<j))&&!completed(sessions[j].lock))
        return error(status,409,"training invalidated");
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddNumberToObject(o,"session_id",index);cJSON_AddStringToObject(o,"boot_id",boot);
    cJSON_AddStringToObject(o,"mode","retrospective_shadow");cJSON_AddBoolToObject(o,"not_holdout_prediction_lock",true);
    cJSON_AddNumberToObject(o,"upstream_threshold_mc_operator",threshold);cJSON_AddNumberToObject(o,"downstream_threshold_mc",t.threshold_mc);
    cJSON_AddBoolToObject(o,"propagation_valid",transit.valid);
    if(evidence.source.valid){ciqdiag::add_u64(o,"upstream_lower_ms",evidence.source.lower_ms);ciqdiag::add_u64(o,"upstream_upper_ms",evidence.source.upper_ms);
        ciqdiag::add_u64(o,"upstream_first_seq",evidence.source.first_seq);ciqdiag::add_u64(o,"upstream_last_seq",evidence.source.last_seq);}
    if(downstream_hi){ciqdiag::add_u64(o,"downstream_lower_ms",downstream_lo);ciqdiag::add_u64(o,"downstream_upper_ms",downstream_hi);}
    if(transit.valid){ciqdiag::add_u64(o,"propagation_lower_ms",transit.lower_ms);ciqdiag::add_u64(o,"propagation_upper_ms",transit.upper_ms);}
    const auto& h=evidence.heat;cJSON_AddBoolToObject(o,"draw_heat_proxy_valid",h.valid);
    cJSON_AddNullToObject(o,"net_cylinder_energy_kwh");cJSON_AddNullToObject(o,"fusion_absolute_usable_l");
    if(h.valid){
        cJSON_AddNumberToObject(o,"mean_hot_pipe_c",h.mean_outlet_c);cJSON_AddNumberToObject(o,"mean_inlet_pipe_c",h.mean_inlet_c);
        cJSON_AddNumberToObject(o,"draw_heat_proxy_kwh",h.kwh);cJSON_AddNumberToObject(o,"min_sample_proxy_kwh",h.min_proxy_kwh);cJSON_AddNumberToObject(o,"max_sample_proxy_kwh",h.max_proxy_kwh);
        ciqdiag::add_u64(o,"heat_first_model_seq",h.first_seq);ciqdiag::add_u64(o,"heat_last_model_seq",h.last_seq);
    }
    const auto& p=evidence.comparison;cJSON_AddBoolToObject(o,"paired_reference_valid",p.valid);
    if(p.valid){
        ciqdiag::add_u64(o,"before_model_seq",p.before_seq);ciqdiag::add_u64(o,"after_model_seq",p.after_seq);
        ciqdiag::add_u64(o,"before_sample_ms",p.before_ms);ciqdiag::add_u64(o,"after_sample_ms",p.after_ms);
        cJSON_AddNumberToObject(o,"ha_35_before_l",p.before.reference_35c_l);cJSON_AddNumberToObject(o,"ha_35_after_l",p.after.reference_35c_l);
    }
    auto* targets=cJSON_AddArrayToObject(o,"targets");if(!targets){cJSON_Delete(o);return nullptr;}
    for(unsigned i=0;i<comparison_count;++i){
        auto* item=cJSON_CreateObject();if(!item||!cJSON_AddItemToArray(targets,item)){cJSON_Delete(item);cJSON_Delete(o);return nullptr;}
        cJSON_AddNumberToObject(item,"target_c",comparison_targets[i]);
        if(p.valid){
            cJSON_AddNumberToObject(item,"ciq_raw_before_l",p.before.comparison_raw_l[i]);cJSON_AddNumberToObject(item,"ciq_raw_after_l",p.after.comparison_raw_l[i]);
            cJSON_AddNumberToObject(item,"ciq_gated_before_l",p.before.comparison_gated_l[i]);cJSON_AddNumberToObject(item,"ciq_gated_after_l",p.after.comparison_gated_l[i]);
            cJSON_AddNumberToObject(item,"ciq_gated_change_l",p.after.comparison_gated_l[i]-p.before.comparison_gated_l[i]);
        }
        const auto equivalent=h.valid?energy_equivalent_l(h.kwh,comparison_targets[i],h.mean_inlet_c):EnergyVolume{};
        if(equivalent.valid)cJSON_AddNumberToObject(item,"draw_energy_equivalent_l",equivalent.litres);else cJSON_AddNullToObject(item,"draw_energy_equivalent_l");
    }
    status=200;return o;
}
cJSON* budget_request(const cJSON* body,int& status){
    const char* keys[]={"meter","session_id","efficiency","daily_loss_kwh","initial_energy_kwh","reference_mc"};
    int32_t index=0,reference=0;
    auto range=[&](const char* key,ScenarioRange& out,double maximum){
        const auto* x=field(body,key);if(!cJSON_IsArray(x)||cJSON_GetArraySize(x)!=3)return false;
        double* values[]={&out.lo,&out.mid,&out.hi};
        for(int i=0;i<3;++i){const auto* q=cJSON_GetArrayItem(x,i);if(!cJSON_IsNumber(q))return false;*values[i]=q->valuedouble;}
        return range_valid(out,maximum);
    };
    if(!mutex||!sessions)return error(status,503,"calibration unavailable");
    Guard guard;if(!storage_ok)return error(status,503,"calibration storage locked");
    ScenarioRange eta,loss,initial;
    if(!fields(body,keys,6)||!integer(body,"session_id",index,0,int32_t(count))||
       !integer(body,"reference_mc",reference,-55000,125000)||!range("efficiency",eta,1)||
       !range("daily_loss_kwh",loss,100))return error(status,400,"invalid budget assumptions");
    const bool has_initial=!cJSON_IsNull(field(body,"initial_energy_kwh"));
    if(has_initial&&!range("initial_energy_kwh",initial,1000))return error(status,400,"invalid initial energy scenario");
    int meter_status=503;
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> meter(meter_interval_request(field(body,"meter"),meter_status),&cJSON_Delete);
    if(!meter)return error(status,503,"meter unavailable");
    if(meter_status!=200){status=meter_status;return meter.release();}
    uint64_t a=0,b=0,c=0,d=0,start=0,stop=0;
    auto* boot=field(meter.get(),"boot_id");auto* power=field(meter.get(),"combined_power_integral_kwh");
    auto* inner=field(meter.get(),"combined_counter_inner_kwh");auto* outer=field(meter.get(),"combined_counter_outer_kwh");
    if(!cJSON_IsString(boot)||!cJSON_IsTrue(field(meter.get(),"observed_stream_contiguous"))||
       !cJSON_IsTrue(field(meter.get(),"receipt_clock_aligned"))||!u64(meter.get(),"start_s3_lo",a)||
       !u64(meter.get(),"start_s3_hi",b)||!u64(meter.get(),"stop_s3_lo",c)||!u64(meter.get(),"stop_s3_hi",d)||
       !u64(meter.get(),"start_c6_ms",start)||!u64(meter.get(),"stop_c6_ms",stop)||a>b||b>=c||c>d||
       !cJSON_IsNumber(power)||!cJSON_IsNumber(inner)||!cJSON_IsNumber(outer)||
       !std::isfinite(power->valuedouble)||!std::isfinite(inner->valuedouble)||!std::isfinite(outer->valuedouble)||
       power->valuedouble<0||inner->valuedouble<0||outer->valuedouble<inner->valuedouble)
        return error(status,409,"complete aligned power and counter evidence required");
    ScenarioRange electrical{std::min(inner->valuedouble,power->valuedouble),power->valuedouble,std::max(outer->valuedouble,power->valuedouble)},draw{};
    uint64_t ds=0,de=0;uint32_t revision=0;DrawHeat h{};
    const Session* session=index?&sessions[index-1]:nullptr;
    if(session){
        const auto& l=session->lock;const auto& f=session->fusion;
        if(!session->fusion_known||l.trial.path!=OutletPath::hot||!completed(l))return error(status,409,"completed hot fusion session required");
        for(unsigned j=0;j<unsigned(index-1);++j)if((f.training_mask&(uint64_t(1)<<j))&&!completed(sessions[j].lock))
            return error(status,409,"training invalidated");
        char expected[33];ciqdiag::hex(l.trial.boot.data(),16,expected);
        if(std::strcmp(expected,boot->valuestring)||f.flow_start<=b||f.flow_stop>=c)return error(status,409,"draw not contained in aligned interval");
        ds=f.flow_start;de=f.flow_stop;revision=f.sensor_revision;
        const auto e=draw_evidence(expected,ds,de,revision,NAN,double(f.min_ml)/1000,double(f.estimate_ml)/1000,double(f.max_ml)/1000);
        if(!e.complete||!e.heat.valid)return error(status,409,"draw heat evidence unavailable");
        h=e.heat;draw={h.min_proxy_kwh,h.kwh,h.max_proxy_kwh};
    }
    const auto info=archive_info();
    if(!info.available||!info.oldest||std::strcmp(info.boot_id,boot->valuestring))return error(status,409,"model archive unavailable");
    auto* rows=new(std::nothrow) ArchiveRing::Entry[16];if(!rows)return error(status,503,"allocation failed");
    BudgetFlowWindow window(a,d,ds,de);
    uint64_t cursor=info.oldest-1;unsigned passes=0;bool intact=true;
    while(cursor<info.newest){
        ArchiveInfo current{};ArchiveRing::Page p{};
        if(archive_read(info.boot_id,cursor,rows,16,current,p)!=ArchiveRead::ok||p.lost||!p.count||current.dropped!=info.dropped){intact=false;break;}
        for(size_t i=0;i<p.count&&rows[i].seq<=info.newest;++i)window.add(rows[i].seq,rows[i].value);
        cursor=p.next_cursor;if(++passes%16==0)vTaskDelay(1);
    }
    delete[] rows;
    if(!intact||archive_info().dropped!=info.dropped||!window.valid()||(session&&window.revision()!=revision))
        return error(status,409,"additional flow or incomplete model window");
    if(session){
        if(!completed(session->lock))return error(status,409,"event invalidated");
        for(unsigned j=0;j<unsigned(index-1);++j)if((session->fusion.training_mask&(uint64_t(1)<<j))&&!completed(sessions[j].lock))
            return error(status,409,"training invalidated");
    }
    const auto r=energy_budget(electrical,draw,eta,loss,stop-start,has_initial?&initial:nullptr);
    if(!r.valid)return error(status,409,"budget inputs outside scenario domain");
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddStringToObject(o,"mode","retrospective_conditional_scenario");
    cJSON_AddNumberToObject(o,"session_id",index);cJSON_AddNumberToObject(o,"reference_mc_operator",reference);
    cJSON_AddItemToObject(o,"meter_interval",meter.release());
    ciqdiag::add_u64(o,"first_model_seq",window.first_seq());ciqdiag::add_u64(o,"last_model_seq",window.last_seq());
    cJSON_AddNumberToObject(o,"sensor_revision",window.revision());
    auto add=[&](const char* k,const ScenarioRange& v){auto* a=cJSON_AddArrayToObject(o,k);if(a){cJSON_AddItemToArray(a,cJSON_CreateNumber(v.lo));cJSON_AddItemToArray(a,cJSON_CreateNumber(v.mid));cJSON_AddItemToArray(a,cJSON_CreateNumber(v.hi));}};
    add("electrical_proxy_kwh",electrical);add("efficiency_operator",eta);add("daily_loss_kwh_operator",loss);
    add("heater_heat_scenario_kwh",r.heat);add("draw_heat_proxy_kwh",draw);add("standing_loss_scenario_kwh",r.loss);add("net_change_scenario_kwh",r.change);
    if(session){ciqdiag::add_u64(o,"draw_first_model_seq",h.first_seq);ciqdiag::add_u64(o,"draw_last_model_seq",h.last_seq);}
    if(r.final_known){add("initial_energy_kwh_operator",initial);add("final_energy_scenario_kwh",r.final);cJSON_AddBoolToObject(o,"negative_energy_scenario",r.final.lo<0);}
    else {cJSON_AddNullToObject(o,"initial_energy_kwh_operator");cJSON_AddNullToObject(o,"final_energy_scenario_kwh");}
    cJSON_AddNullToObject(o,"verified_net_cylinder_energy_kwh");cJSON_AddNullToObject(o,"fusion_absolute_usable_l");
    cJSON_AddBoolToObject(o,"power_outside_counter_proxy_range",power->valuedouble<inner->valuedouble||power->valuedouble>outer->valuedouble);
    status=200;return o;
}
cJSON* calibration_page(unsigned after,unsigned limit){
    if(!mutex||!limit||limit>8)return nullptr;
    Guard guard;auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddBoolToObject(o,"storage_ok",storage_ok);cJSON_AddStringToObject(o,"storage_error",esp_err_to_name(storage_error));
    cJSON_AddNumberToObject(o,"count",count);cJSON_AddNumberToObject(o,"capacity",outlet_trial_capacity);cJSON_AddBoolToObject(o,"cursor_valid",after<=count);
    auto* rows=cJSON_AddArrayToObject(o,"records");if(!rows){cJSON_Delete(o);return nullptr;}
    unsigned next=after;
    if(after<=count)for(unsigned i=after;i<count&&i-after<limit;++i){auto* r=row(i);if(!r||!cJSON_AddItemToArray(rows,r)){cJSON_Delete(r);cJSON_Delete(o);return nullptr;}next=i+1;}
    cJSON_AddNumberToObject(o,"next_cursor",next);cJSON_AddBoolToObject(o,"more",next<count);return o;
}
}
