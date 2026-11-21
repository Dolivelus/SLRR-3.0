// The test harness the research recommends: for each compound print peak mu,
// peak slip and the asymptote ratio Ys/D at 2, 4 and 6 kN.
#include "pacejka.h"
#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
using namespace slrr;

struct Set { std::string name; PacA a; PacB b; PacC c; bool hasA=false,hasB=false,hasC=false; };

static std::string trim(const std::string& s){size_t a=0,b=s.size();
    while(a<b&&isspace((unsigned char)s[a]))a++;while(b>a&&isspace((unsigned char)s[b-1]))b--;
    return s.substr(a,b-a);}

static bool load(const char* path, Set& o){
    FILE* f=fopen(path,"rb"); if(!f) return false;
    char ln[512]; std::string sec;
    while(fgets(ln,sizeof ln,f)){
        std::string s=trim(ln);
        size_t h=s.find('#'); if(h!=std::string::npos) s=trim(s.substr(0,h));
        if(s.empty()) continue;
        if(s[0]=='['){ size_t e=s.find(']'); sec = e!=std::string::npos? s.substr(1,e-1):""; continue; }
        size_t eq=s.find('='); if(eq==std::string::npos) continue;
        std::string k=trim(s.substr(0,eq)), v=trim(s.substr(eq+1));
        if(k.empty()) continue;
        if(sec=="tyre"&&k=="name"){ o.name=v; continue; }
        int i=atoi(k.c_str()+1); float fv=(float)atof(v.c_str());
        if(sec=="lateral"&&k[0]=='a'&&i>=0&&i<18){o.a.a[i]=fv;o.hasA=true;}
        else if(sec=="longitudinal"&&k[0]=='b'&&i>=0&&i<14){o.b.b[i]=fv;o.hasB=true;}
        else if(sec=="aligning"&&k[0]=='c'&&i>=0&&i<21){o.c.c[i]=fv;o.hasC=true;}
    }
    fclose(f); return o.hasA||o.hasB;
}

int main(int argc,char** argv){
    std::printf("=== compound check: peak mu, peak slip, asymptote ratio ===\n");
    std::printf("Ys/D = sin(C*pi/2): 1.00 means no breakaway at all, negative\n");
    std::printf("means C > 2 and the tail needs E to stay positive.\n");
    std::printf("Published practice sits near 0.75..0.90.\n\n");
    for(int i=1;i<argc;i++){
        Set s;
        if(!load(argv[i],s)){ std::printf("%-28s  (unreadable)\n", argv[i]); continue; }
        std::printf("%s\n", s.name.empty()? argv[i] : s.name.c_str());
        if(s.hasA) std::printf("   lateral  C=%.3f  Ys/D=%+.3f\n", s.a.a[0], tailFraction(s.a.a[0]));
        if(s.hasB) std::printf("   longit.  C=%.3f  Ys/D=%+.3f\n", s.b.b[0], tailFraction(s.b.b[0]));
        std::printf("   %-7s %-10s %-10s %-11s %-10s %-10s %s\n",
                    "Fz kN","mu_y","peak deg","N/deg","mu_x","peak %","Mz pk/Fy pk");
        for(float fz : {2.f,4.f,6.f}){
            float pk=-1e30f,at=0; for(float d=0;d<=40;d+=0.01f){float v=pac94Lateral(s.a,fz,d,0);if(v>pk){pk=v;at=d;}}
            float st=(pac94Lateral(s.a,fz,0.05f,0)-pac94Lateral(s.a,fz,-0.05f,0))/0.1f;
            float px=-1e30f,ax=0; for(float k=0;k<=80;k+=0.02f){float v=pac94Long(s.b,fz,k);if(v>px){px=v;ax=k;}}
            float mz=0,mat=0; if(s.hasC){for(float d=0;d<=40;d+=0.01f){float v=pac94Align(s.c,fz,d,0);
                if(std::fabs(v)>std::fabs(mz)){mz=v;mat=d;}}}
            std::printf("   %-7.0f %-10.3f %-10.2f %-11.0f %-10.3f %-10.1f %s\n",
                fz, pk/(fz*1000.f), at, st,
                s.hasB? px/(fz*1000.f):0.f, s.hasB? ax:0.f,
                s.hasC? (at>0? (std::string(std::to_string(mat/at).substr(0,5))+" ("+std::to_string((int)mat)+" deg)").c_str():"-") : "-");
        }
        std::printf("\n");
    }
    return 0;
}
