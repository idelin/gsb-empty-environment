#include "mincut/mincut.hpp"
#include <iostream>
int main(){mincut::MinCutGraph g(4); g.add_edge(0,1,3); g.add_edge(1,2,1); g.add_edge(2,3,4); g.add_edge(0,3,2); auto x=g.global_min_cut(); std::cout<<x.value<<" part"; for(auto s:x.partition)std::cout<<" "<<(int)s; std::cout<<"\\n"; for(int a=0;a<4;a++)for(int b=a+1;b<4;b++)std::cout<<a<<","<<b<<"="<<g.min_cut(a,b)<<"\\n";}
