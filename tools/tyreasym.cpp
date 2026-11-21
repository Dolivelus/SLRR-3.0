#include "pacejka.h"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
using namespace slrr;
static std::string trim(const std::string&s){size_t a=0,b=s.size();
 while(a<b&&isspace((unsigned char)s[a]))a++;while(b>a&&isspace((unsigned char)s[b-1]))b--;return s.substr(a,b-a);}
int main(int argc,char**argv){
 printf("=== lateral vs longitudinal load sensitivity ===\n");
 printf("Real data gives longitudinal mu ~2.8x more load-sensitive than\n");
 printf("lateral. These sets now carry that split.\n\n");
 for(int i=1;i<argc;i++){
  PacA a{}; PacB b{}; std::string nm=argv[i], sec;
  FILE*f=fopen(argv[i],"rb"); if(!f) continue; char ln[512];
  while(fgets(ln,sizeof ln,f)){ std::string s=trim(ln);
   size_t h=s.find('#'); if(h!=std::string::npos)s=trim(s.substr(0,h));
   if(s.empty())continue;
   if(s[0]=='['){size_t e=s.find(']');sec=e!=std::string::npos?s.substr(1,e-1):"";continue;}
   size_t eq=s.find('='); if(eq==std::string::npos)continue;
   std::string k=trim(s.substr(0,eq)),v=trim(s.substr(eq+1));
   if(sec=="tyre"&&k=="name"){nm=v;continue;}
   int j=atoi(k.c_str()+1); float fv=(float)atof(v.c_str());
   if(sec=="lateral"&&k[0]=='a'&&j<18)a.a[j]=fv;
   else if(sec=="longitudinal"&&k[0]=='b'&&j<14)b.b[j]=fv; }
  fclose(f);
  printf("%s\n",nm.c_str());
  printf("   %-8s %-9s %-9s %-9s %s\n","Fz kN","mu_y","mu_x","mu_x/mu_y","drop from 2 kN");
  float y0=0,x0=0;
  for(float fz:{2.f,4.f,6.f,8.f}){
   float py=-1e30f,px=-1e30f;
   for(float d=0;d<=40;d+=0.02f)py=std::fmax(py,pac94Lateral(a,fz,d,0));
   for(float k2=0;k2<=80;k2+=0.05f)px=std::fmax(px,pac94Long(b,fz,k2));
   float my=py/(fz*1000),mx=px/(fz*1000);
   if(fz==2.f){y0=my;x0=mx;}
   printf("   %-8.0f %-9.3f %-9.3f %-9.3f y %+.0f%%  x %+.0f%%\n",
     fz,my,mx,mx/my,100*(my/y0-1),100*(mx/x0-1));
  }
  printf("\n");
 }
 return 0;}
