#include "vterm_session.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using namespace lterm;
int main(int argc,char**argv){
  std::string args; for(int i=0;i<40;i++) args+="1;";
  std::vector<std::string> pre = {
   "\x1b\xc3", "\x1b\xc3\xc3", "\x1b \xc3", "\x1b#\xc3", "\x1b(\xc3", "\x1b \x1b\xc3",
   "\x1b]0;t\x1b\xc3", "\x1b]0;t\x1b\x07", "\x1b]0;t\x1b\x01\x02", "\x1b]0;t\x1b\x01\x07",
   "\x1b]12\x01" "34;t\x1b\xc3", "\x1b]\xc3", "\x1b]0\x1b\xc3",
   "\x1bP\xc3", "\x1bPq\x1b\xc3", "\x1bP1;2\x1b\xc3", "\x1bP\x1b\xc3",
   "\x1b_x\x1b\xc3", "\x1b^x\x1b\x07", "\x1bXx\x1b\x01\xc3",
   "\x1b[1\x1b\xc3", "\x1b[?\x1b\xc3", "\x1b[1 \x1b\xc3", "\x1b(\x1b\xc3", "\x1b]0;t\x1b\x1b\xc3",
   "\x1b]0;t\x1b\x7f\xc3", "\x1b]0;t\x1b\x00\xc3", "\x1b\x01\xc3", "\x1b\x7f\xc3",
   "\x1b]0;t\x1b\x18\x1b\xc3", "\xcc\x81\x1b F", "\x1b%G", "\x1b \x1b F",
  };
  std::vector<std::string> pay = {"[" + args + "mA", "[bA", "[99999999999999999999mA"};
  int k=atoi(argv[1]), p=atoi(argv[2]); bool split=argc>3;
  std::string q = pre[k]; if (k==30||k==31||k==32) q += "\x1b"; q += pay[p];
  if (k==26) q = std::string("\x1b]0;t\x1b\x00\xc3",9) + pay[p];
  VtermSession s(4,40);
  if(split) for(char c:q) s.feed(&c,1); else s.feed(q.data(),q.size());
  if(argc>4){ VtermSession t(4,40); for(size_t i=1;i<q.size();i++){ VtermSession u(4,40); u.feed(q.data(),i); u.feed(q.data()+i,q.size()-i);} }
  printf("ok %d %d\n",k,p);
  return (int)pre.size();
}
