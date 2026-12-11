#include <cmath>
#include <cstdio>
#include <vector>

#include "cnested/nesting.h"
#include "cnested/math_util.h"

using namespace cnested;
using cnested::detail::PI;
using cnested::detail::rotate;
using namespace cnested::detail;

namespace {

Curve seg(Vec2 a, Vec2 b) {
    Curve c; c.a = a; c.b = b; c.is_arc = false; return c;
}

// Stadium (rounded capsule) outer loop, CCW, total length L and width W.
Loop stadium(real L, real W) {
    real r = W / 2;
    Vec2 bl{r, 0}, br{L - r, 0}, tr{L - r, W}, tl{r, W};
    Vec2 cr{L - r, r}, cl{r, r};
    Loop l;
    l.curves = {
        seg(bl, br),
        Curve{br, tr, cr, true, true},    // right cap CCW
        seg(tr, tl),
        Curve{tl, bl, cl, true, true},    // left cap CCW
    };
    return l;
}

Loop rect(real x0, real y0, real x1, real y1) {
    return Loop{{seg({x0, y0}, {x1, y0}), seg({x1, y0}, {x1, y1}),
                 seg({x1, y1}, {x0, y1}), seg({x0, y1}, {x0, y0})}};
}

void write_svg(const NestingInput& in, const NestingResult& r,
               const char* path) {
    std::FILE* f = std::fopen(path, "w");
    if (!f) return;
    real scale = 600.0L / in.strip_width;
    std::fprintf(f,
        "<svg xmlns='http://www.w3.org/2000/svg' width='%.0f' height='%.0f'>\n",
        double(r.length * scale) + 20, double(in.strip_width * scale) + 20);
    std::fprintf(f, "<rect x='10' y='10' width='%.2f' height='%.2f' "
                 "fill='none' stroke='#888'/>\n",
                 double(r.length * scale), double(in.strip_width * scale));
    for (const Placement& pl : r.placements) {
        const Part& p = in.parts[pl.part_index];
        real ca = std::cos(pl.rotation), sa = std::sin(pl.rotation);
        std::fprintf(f, "<g fill='#cfe8ff' stroke='#0b4f8a' stroke-width='1'>\n");
        for (const Loop* lp : std::vector<const Loop*>{&p.outer}) {
            (void)lp;
            for (const Curve& c : p.outer.curves) {
                Vec2 a = rotate(c.a, ca, sa) + pl.pos;
                Vec2 b = rotate(c.b, ca, sa) + pl.pos;
                if (!c.is_arc) {
                    std::fprintf(f, "<line x1='%.2f' y1='%.2f' x2='%.2f' y2='%.2f'/>\n",
                                 double(a.x * scale) + 10, double(a.y * scale) + 10,
                                 double(b.x * scale) + 10, double(b.y * scale) + 10);
                } else {
                    Vec2 cc = rotate(c.center, ca, sa) + pl.pos;
                    real rr = std::hypot(c.a.x - c.center.x, c.a.y - c.center.y);
                    int large = 0;
                    real sa0 = std::atan2(c.a.y - c.center.y, c.a.x - c.center.x);
                    real sa1 = std::atan2(c.b.y - c.center.y, c.b.x - c.center.x);
                    real span = c.sweep ? std::fmod(sa1 - sa0 + 2 * PI, 2 * PI)
                                        : std::fmod(sa0 - sa1 + 2 * PI, 2 * PI);
                    large = span > PI ? 1 : 0;
                    std::fprintf(f,
                        "<path d='M%.2f %.2f A%.2f %.2f 0 %d %d %.2f %.2f' fill='none'/>\n",
                        double(a.x * scale) + 10, double(a.y * scale) + 10,
                        double(rr * scale), double(rr * scale), large,
                        c.sweep ? 1 : 0,
                        double(b.x * scale) + 10, double(b.y * scale) + 10);
                    (void)cc;
                }
            }
        }
        std::fprintf(f, "</g>\n");
    }
    std::fprintf(f, "</svg>\n");
    std::fclose(f);
}

}  // namespace

int main() {
    NestingInput in;
    in.strip_width = 40;
    in.clearance = 0.3;
    in.restarts = 4;

    // Rounded capsule parts (arc tangency) plus a holed plate.
    for (int i = 0; i < 8; ++i) {
        Part p;
        p.name = "capsule";
        p.outer = stadium(6, 2.5);
        p.allowed_rotations = {0, PI / 2, PI, 3 * PI / 2};
        in.parts.push_back(p);
    }
    Part plate;
    plate.name = "holed-plate";
    plate.outer = rect(0, 0, 12, 12);
    plate.holes.push_back(rect(4, 4, 8, 8));
    plate.allowed_rotations = {0, PI / 2};
    in.parts.push_back(plate);

    NestingResult r = nest(in);
    std::printf("status        : %s\n", status_message(r.status));
    if (r.status != Status::Ok) return 1;
    std::printf("placements    : %zu\n", r.placements.size());
    std::printf("coil length   : %.6f\n", double(r.length));
    std::printf("material area : %.6f\n", double(r.material_area));
    std::printf("utilization   : %.4f (%.2f%%)\n", double(r.utilization),
                double(r.utilization * 100));
    for (const Placement& p : r.placements)
        std::printf("  part[%zu] rot=%.3f pos=(%.4f, %.4f)\n",
                    p.part_index, double(p.rotation),
                    double(p.pos.x), double(p.pos.y));
    write_svg(in, r, "nesting_demo.svg");
    std::printf("svg written   : nesting_demo.svg\n");
    return 0;
}
