#include "mincut/mincut.hpp"
#include <iostream>
#include <vector>
#include <utility>
int main(){mincut::MinCutGraph g(6); std::vector<std::pair<std::pair<int,int>,unsigned long long>> es={{{3,4},832},{{3,1},15},{{2,4},203},{{2,4},161},{{1,3},177},{{0,3},50},{{4,5},538},{{5,3},435},{{2,0},308},{{1,0},208},{{2,1},752},{{1,1},823},{{5,3},629},{{1,3},294},{{3,3},578},{{5,1},801},{{3,2},463},{{5,4},132},{{4,2},853},{{5,2},759},{{4,5},592},{{2,5},807},{{0,0},415},{{4,4},46}}; for(auto&e:es)g.add_edge(e.first.first,e.first.second,e.second); auto x=g.global_min_cut(); std::cout<<"global "<<x.value<<"\\n"; for(int a=0;a<6;a++)for(int b=a+1;b<6;b++)std::cout<<a<<","<<b<<"="<<g.min_cut(a,b)<<"\\n";}
