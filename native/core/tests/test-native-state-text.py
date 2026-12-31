#!/usr/bin/env python3
"""Run production write_state for a mod whose native.json is not UTF-8: the parser's message holds the file's raw bytes."""
import os
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[3]
source = Path(os.environ.get('KILN_NATIVE_SOURCE', root / 'native/core/src/native_mods.cpp')).read_text()
write_state = source[source.index('void write_state() {'):source.index('// ---- loading ----')]
out = Path(os.environ['KILN_OUT']) / 'native-state-text'
out.mkdir(parents=True, exist_ok=True)
preamble = r'''
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>
#include "nlohmann/json.hpp"
namespace fs = std::filesystem;
using nlohmann::json;
struct Dll { std::string file, status="pending"; int error=0; double ms=-1; };
struct Mod {
 std::string key,id,name,version,folder,source,init,reason,chain_proxy;
 unsigned phase=1;int state=0;std::vector<Dll> dlls;std::vector<std::string> notes;
 int load_index=-1;bool init_called=false,init_faulted=false;int init_result=0;unsigned long init_fault=0;double init_ms=0;
};
struct Row { std::string path,source,status,note;int error=0,order=0;double ms=-1; };
struct LateDll { Row row; };
std::recursive_mutex g_mutex;
std::deque<Mod> g_mods;
std::vector<LateDll> g_late;
const char* const kPhases[]={"dllmain","early","boot","world"};
const char* g_last_phase="early";
const char* kVersion="test";
bool g_hooks=true,g_world_ran=false;
std::string written;
const char* st_name(int){return "failed";}
int GetCurrentProcessId(){return 1;}
std::string utc_now(){return "now";}
std::string side_name(){return "client";}
const char* native_policy_name(int){return "on";}
struct Config {int native_policy=0;} test_config;const Config& config(){return test_config;}
struct Paths {fs::path state;} test_paths;const Paths& paths(){return test_paths;}
std::string u8(const fs::path& p){return p.string();}
void queue_report(const fs::path&,std::string text){written=std::move(text);}
bool write_file_atomic(const fs::path&,const std::string& text){written=text;return true;}
#define KLOG_W(...) ((void)u8(file))
'''
main = r'''
int main(){
 int failures=0;auto check=[&](bool b,const char* s){if(!b){++failures;std::cerr<<"FAIL "<<s<<"\n";}};
 Mod bad;bad.key="folder:cafe";
 try {(void)json::parse("{\"name\": \"caf\xe9\"}");}
 catch(const std::exception& e){bad.reason=std::string("native.json is not valid JSON: ")+e.what();}
 check(bad.reason.find('\xe9')!=std::string::npos,"the parser's message holds the raw byte");
 Mod good;good.id="doors";good.name="T\xc3\xbcren";
 g_mods={bad,good};
 for(bool later:{false,true}){
  g_world_ran=later;written.clear();
  try {write_state();} catch(const std::exception& e){std::cerr<<e.what()<<"\n";}
  const json doc=json::parse(written,nullptr,false);
  check(!doc.is_discarded() && doc["mods"].size()==2,"the state file lists every mod");
  if(doc.is_discarded()) continue;
  check(doc["mods"][0]["reason"].get<std::string>().starts_with("native.json is not valid JSON: "),"the reason stays readable");
  check(doc["mods"][1]["name"]=="T\xc3\xbcren","valid text is unchanged");
 }
 std::cout<<(failures?"FAILED\n":"native state text: all checks passed\n");return failures?1:0;
}
'''
(out / 'test.cpp').write_text(preamble + write_state + main)
subprocess.run(['c++', '-std=c++20', '-O0', '-g0', '-pthread', '-I'+str(root/'native/third_party'),
                str(out/'test.cpp'), '-o', str(out/'test')], check=True)
subprocess.run([str(out/'test')], check=True)
