// SPDX-License-Identifier: MIT
#include "../new_world.h"
#include <fstream>
#include <cstdio>
#include <unistd.h>
int main() {
    char dir[]="/tmp/kiln-new-world-XXXXXX";
    if(!mkdtemp(dir)) return 2;
    const auto path=std::filesystem::path(dir)/"world.ksd";
    int fail=0, checks=0;
    auto check=[&](bool ok,const char* name) {++checks;if(!ok){++fail;std::fprintf(stderr,"FAIL %s\n",name);}};
    // path, header read, identity read, revision, GUID: what the game holds after the load step
    auto is_new=[](const std::filesystem::path& p,bool header,bool identity,uint32_t revision,bool guid) {
        return kiln::saves::new_world_file(p,header,identity,revision,guid);
    };
    check(is_new(path,false,true,0,true),"a new local world: a GUID, revision 0 and no file");
    const auto cloud=std::filesystem::path(dir)/"userdata"/"1"/"1203620"/"remote";
    std::filesystem::create_directories(cloud);
    check(is_new(cloud/"world1.ksd",false,true,0,true),"a new Steam Cloud world in the one account's folder");
    check(!is_new(cloud/"world2.ksd",false,true,7,true),"an existing Steam Cloud world without its local copy");
    check(!is_new(cloud/"world2.ksd",false,true,1,true),"a world saved once without its local copy");
    check(!is_new(std::filesystem::path(dir)/"nowhere"/"world.ksd",false,true,0,true),"an absent save folder is unknown");
    check(!is_new({},false,true,0,true),"an unknown slot or account is not new-world proof");
    check(!is_new(path,false,false,0,true),"an unreadable engine identity is not new-world proof");
    check(!is_new(path,false,false,0,false),"no identity read at all is not new-world proof");
    check(!is_new(path,false,true,0,false),"revision 0 without a GUID is not a loaded world's identity");
    {std::ofstream f(path);f<<"unreadable header";}
    check(!is_new(path,false,true,0,true),"an existing file with an unreadable header is not a new world");
    check(!is_new(path,true,true,0,true),"an existing readable save is not new");
    std::filesystem::remove(path);
    std::filesystem::create_symlink(path.parent_path()/"missing",path);
    check(!is_new(path,false,true,0,true),"a dangling symlink is not new-world proof");
    std::filesystem::remove_all(dir);
    std::printf("new world proof: %d passed, %d failed\n",checks-fail,fail);
    return fail?1:0;
}
