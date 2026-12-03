#include "vterm_session.hpp"
#include "search.hpp"
#include "selection.hpp"
#include <cstdio>
#include <cstring>
using namespace lterm;
int main(){
  VtermSession s(4,5);
  const char* t="abcd\xe6\xbc\xa2" "e\xcc\x81\xcc\x82 \xff\xf4\x90\x80\x80!";
  s.feed(t,strlen(t));
  for(int r=0;r<3;r++) printf("row%d=[%s]\n",r,s.rowText(r).c_str());
  auto hits=findAll(s,"\xe6\xbc\xa2",true,64); printf("hits=%zu\n",hits.size());
  Selection sel; sel.begin(s,SelPos{s.topLine(),0},SelectMode::Char); sel.extend(s,SelPos{s.topLine()+2,4});
  printf("sel=[%s]\n",sel.text(s).c_str());
}
