#include "vterm_session.hpp"
#include "search.hpp"
#include "selection.hpp"
#include <cstdio>
#include <cstring>
using namespace lterm;
static void t(const char* in){ VtermSession s(4,5); s.feed(in,strlen(in));
  Selection sel; sel.begin(s,SelPos{s.topLine(),0},SelectMode::Char); sel.extend(s,SelPos{s.topLine()+2,4});
  printf("[%s] search'd 漢'=%zu\n",sel.text(s).c_str(), findAll(s,"d\xe6\xbc\xa2",true,9).size()); }
int main(){ t("abcd\xe6\xbc\xa2xy"); t("abcd \xe6\xbc\xa2"); t("abcd\r\n\xe6\xbc\xa2"); t("abcde\xe6\xbc\xa2"); }
