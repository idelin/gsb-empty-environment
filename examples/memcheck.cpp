#include <cstdio>
#include <cstdlib>
#include <sys/resource.h>
#include "cnested/nesting.h"
#include "cnested/math_util.h"
using namespace cnested;
using cnested::detail::PI;
static Curve sg(Vec2 a,Vec2 b){Curve c;c.a=a;c.b=b;c.is_arc=false;return c;}
Loop rect(real x0,real y0,real x1,real y1){
  return Loop{{sg({x0,y0},{x1,y0}),sg({x1,y0},{x1,y1}),
               sg({x1,y1},{x0,y1}),sg({x0,y1},{x0,y0})}};
}
int main(int argc, char** argv){
  int N = argc > 1 ? std::atoi(argv[1]) : 500;
  NestingInput in; in.strip_width=120; in.clearance=0.2; in.restarts=4;
  for(int i=0;i<N;++i){ Part p; real w=4+(i%5),h=3+((i*7)%4);
    p.outer=rect(0,0,w,h);
    if(i%3==0) p.holes.push_back(rect(1,1,w*0.6,h*0.6));
    p.allowed_rotations={0,PI/2}; in.parts.push_back(p);}
  auto r=nest(in);
  std::printf("status=%d placements=%zu len=%.2f util=%.4f\n",
    (int)r.status,r.placements.size(),double(r.length),double(r.utilization));
  rusage ru{};
  getrusage(RUSAGE_SELF, &ru);
  // macOS reports ru_maxrss in bytes.
  std::printf("peak RSS=%.2f MB\n", ru.ru_maxrss / (1024.0 * 1024.0));
  return 0;
}
