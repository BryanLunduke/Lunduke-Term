#include "vterm_session.hpp"
#include <cstdio>
#include <string>
#include <cstring>
using namespace lterm;
int main(int argc,char**argv){
  int which=atoi(argv[1]);
  VtermSession s(4,40);
  std::string args; for(int i=0;i<40;i++) args+="1;";
  std::string q;
  switch(which){
   case 0: q="\x1b[" + args + "mA"; break;                 // control: guarded
   case 1: q="\x1b\xc3[" + args + "mA"; break;             // ESC, 8-bit byte, [
   case 2: q="\x1b]0;t\x1b\xc3[" + args + "mA"; break;     // in OSC string
   case 3: q="a\x1b" "c\x1b[5bZ"; break;                   // REP after RIS
   case 4: q="\x1b\xc3[99999999999999999999mA"; break;     // digit overflow bypass
   case 5: q="\x1b\xc3[bZ"; break;
   case 6: q="\x1b F\x1b[bZ"; break;
   case 7: q="\x1b#8\x1b[bZ"; break;
   case 8: q="\x1b(\xc3B\x1b[bZ"; break;
   case 9: q="\x1bP\xc3[" + args + "mA"; break;
  }
  if(argc>2) for(char c: q) s.feed(&c,1); else s.feed(q.data(),q.size());
  printf("case %d ok row0=[%s]\n",which,s.rowText(0).c_str());
}
