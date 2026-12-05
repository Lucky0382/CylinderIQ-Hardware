#include "tapota_relay.hpp"
#include "../../src/research/ota_uart_wire.hpp"
#include <cstdlib>
#include <cstdio>
#include <cstring>
namespace ciq {
bool tapota_uart_dispatch(const char* method,const char* path,const char* body,int* status,char** response){
    if(strcmp(path,"/research/ota/tap/frame"))return false;
    *response=nullptr;
    auto reply=[&](int code,const char* json){*response=strdup(json);*status=*response?code:503;};
    if(strcmp(method,"POST")||!body){reply(400,"{\"error\":\"request\"}");return true;}
    const auto n=strlen(body);
    if(n<17+46||n>17+2*tapota::max_frame||body[16]!=':'||(n-17)%2){
        reply(400,"{\"error\":\"frame_length\"}");return true;
    }
    Ieee ieee{},canonical{};
    if(!iqota::decode_hex(body,8,canonical.data())){reply(400,"{\"error\":\"ieee\"}");return true;}
    for(size_t i=0;i<8;++i)ieee[i]=canonical[7-i];
    tapota::Frame frame;frame.size=(n-17)/2;
    tapota::Message request,result;
    if(!valid_ieee(ieee)||!iqota::decode_hex(body+17,frame.size,frame.bytes.data())||
       !tapota::decode(frame.bytes.data(),frame.size,request)||request.response){
        reply(400,"{\"error\":\"frame\"}");return true;
    }
    if(!tapota_exchange(ieee,request,result)){reply(504,"{\"error\":\"tapota_reply_unconfirmed\"}");return true;}
    if(!tapota::encode(result,frame)){reply(502,"{\"error\":\"reply_frame\"}");return true;}
    char encoded[2*tapota::max_frame+1]{},json[180]{};
    iqota::encode_hex(frame.bytes.data(),frame.size,encoded);
    snprintf(json,sizeof(json),"{\"frame\":\"%s\"}",encoded);
    reply(200,json);return true;
}
}
