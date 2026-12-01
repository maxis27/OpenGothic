#include HDR
#include <string>
#include <cstdio>
int main(){
  int bad=0;
  for(int p=0;p<140;++p) for(int n=0;n<140;++n) {
    std::string pre(p,'a'), arg(n,'b');
    std::string_view psv(pre);
    { string_frm s(psv, arg.c_str(), 'x', 1234567); std::string exp=pre+arg+"x1234567";
      if(std::string_view(s)!=exp) {bad++;} }
    { string_frm s(arg.c_str(), psv, arg.c_str()); std::string exp=arg+pre+arg;
      if(std::string_view(s)!=exp) {bad++;} }
    { string_frm s(psv, -2147483647-1, 3.5f); std::string exp=pre+"-2147483648"+"3.500000";
      if(std::string_view(s)!=exp) {bad++;} }
  }
  printf("bad=%d\n",bad); return bad!=0;
}
