#include "diagnostics/warp_pose_core.h"
#include <cassert>
#include <thread>
#include <vector>
#include <atomic>
#include <cstdio>
using namespace motorstorm::warp;
int main() {
    { Record rows[2]{};Buffer b;b.prepare(rows,2);assert(!b.active());assert(!b.append({}));assert(b.size()==0); }
    { Record rows[2]{};Buffer b;b.prepare(rows,2);b.open();Record a{};a.object=7;
      assert(b.append(a));a.object=8;assert(b.append(a));a.object=9;assert(!b.append(a));
      assert(!b.active()&&b.quiescent()&&b.size()==2&&b.dropped()==1);
      assert(rows[0].object==7&&rows[1].object==8&&rows[0].sequence==0&&rows[1].sequence==1);
      assert(!b.append(a)&&b.dropped()==1); }
    for(unsigned trial=0;trial<20;++trial) {
        std::vector<Record> rows(12000);Buffer b;b.prepare(rows.data(),rows.size());b.open();
        std::vector<std::thread> writers;
        for(unsigned t=0;t<6;++t)writers.emplace_back([&,t] {
            for(unsigned n=0;n<2000;++n) { Record r{};r.span=t*2000+n+1;r.guest_thread=t;
                for(auto& w:r.words)w=static_cast<unsigned>(r.span);assert(b.append(r)); }
        });
        for(auto& t:writers)t.join();b.close();assert(b.quiescent()&&b.size()==rows.size());
        std::vector<bool> seen(rows.size()+1);
        for(unsigned i=0;i<rows.size();++i) {const auto& r=rows[i];assert(r.sequence==i&&r.span>0&&r.span<=rows.size()&&!seen[r.span]);seen[r.span]=true;for(auto w:r.words)assert(w==r.span);}
    }
    for(unsigned trial=0;trial<100;++trial) {
        std::vector<Record> rows(4096);Buffer b;b.prepare(rows.data(),rows.size());std::atomic<bool> ready{false};b.open();
        std::vector<std::thread> writers;
        for(unsigned t=0;t<4;++t)writers.emplace_back([&,t] {while(!ready.load()){};while(b.active()){Record r{};r.span=t+1;for(auto& w:r.words)w=t+1;b.append(r);}});
        ready=true;std::this_thread::yield();b.close();for(auto& t:writers)t.join();assert(b.quiescent());
        for(unsigned i=0;i<b.size();++i){assert(rows[i].sequence==i);for(auto w:rows[i].words)assert(w==rows[i].span);}
    }
    std::puts("PASS off admission; cap/no overwrite; 20 six-writer publications; 100 concurrent stops");
}
