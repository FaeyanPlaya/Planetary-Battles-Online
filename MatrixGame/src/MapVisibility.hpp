// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <vector>

// Front triangles, clipped conservatively by dropping whole triangles. Opposite oriented
// edges cancel, including UV seams with coincident positions. A box can be rejected only
// when it lies behind the patch, misses every boundary and has nonzero winding inside.
namespace MapVisibility {
// Signed depth, stable for equal keys so the object limit and draw order stay identical.
template<class T, class Depth>
void sort_depth(std::vector<T> &items, std::vector<T> &scratch, Depth depth) {
    if (items.size()<512) {
        std::stable_sort(items.begin(),items.end(),[&](T a,T b){return depth(a)<depth(b);});
        return;
    }
    static_assert(sizeof(unsigned)==4);
    auto key=[&](T item){return unsigned(depth(item)) ^ 0x80000000u;};
    std::array<std::array<size_t,256>,4> offsets{};
    for (auto item:items) {
        unsigned k=key(item);
        for (auto &row:offsets) { ++row[k&255]; k>>=8; }
    }
    scratch.resize(items.size());
    for (unsigned pass=0;pass<4;++pass) {
        auto &row=offsets[pass];
        if (row[(key(items.front())>>(8*pass))&255]==items.size()) continue;
        size_t start=0;
        for (auto &count:row) {
            auto n=count;
            count=start;
            start+=n;
        }
        for (auto item:items) scratch[row[(key(item)>>(8*pass))&255]++]=item;
        items.swap(scratch);
    }
}

struct Point {
    float x, y;
    auto operator<=>(const Point &) const = default;
};
struct Edge {
    Point a, b;
    int sign;
};
struct Box {
    float left, top, right, bottom, near_z;
};
struct Patch {
    std::vector<Edge> edges;
    float depth = 0;
    float left = 0, right = 0, top = 0, bottom = 0;
    void add(Point a, Point b, Point c, float z) {
        if (!std::isfinite(z) || z <= 0) return;
        for (auto v : {a, b, c}) if (!(std::abs(v.x) < 8 && std::abs(v.y) < 8)) return;
        // Projected Y is up. Back faces and nearly edge-on triangles cannot occlude.
        if ((b.x-a.x)*(c.y-a.y) - (b.y-a.y)*(c.x-a.x) >= -1e-8f) return;
        depth = std::max(depth, z);
        auto edge = [&](Point p, Point q) {
            edges.push_back(p < q ? Edge{p,q,1} : Edge{q,p,-1});
        };
        edge(a,b);
        edge(b,c);
        edge(c,a);
    }
    void finish(std::vector<size_t> *scratch=nullptr) {
        size_t used = 0;
        if (edges.size()<48) {
            std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) {
                return a.a == b.a ? a.b < b.b : a.a < b.a;
            });
            for (auto e : edges) {
                if (used && edges[used-1].a == e.a && edges[used-1].b == e.b)
                    edges[used-1].sign += e.sign;
                else edges[used++] = e;
            }
        } else {
            // Cancel matching edges in linear expected time. Hash collisions must
            // never bridge a gap, and signed zero represents the same endpoint.
            std::vector<size_t> local;
            auto &table=scratch ? *scratch : local;
            const size_t size=std::bit_ceil(edges.size()*2);
            table.assign(size,0);
            auto bits=[](float v){return v==0 ? 0u : std::bit_cast<unsigned>(v);};
            for (auto e:edges) {
                unsigned h=bits(e.a.x)*0x9e3779b1u + bits(e.a.y)*0x85ebca77u +
                           bits(e.b.x)*0xc2b2ae3du + bits(e.b.y)*0x27d4eb2fu;
                size_t id=(h^(h>>16))&(size-1);
                while (table[id]) {
                    auto &prev=edges[table[id]-1];
                    if (prev.a==e.a && prev.b==e.b) { prev.sign+=e.sign; break; }
                    id=(id+1)&(size-1);
                }
                if (!table[id]) {
                    edges[used++]=e;
                    table[id]=used;
                }
            }
        }
        edges.resize(used);
        std::erase_if(edges, [](const Edge &e) { return e.sign == 0; });
        left = bottom = 8;
        right = top = -8;
        for (const auto &edge : edges) {
            left = std::min(left, edge.a.x);
            right = std::max(right, edge.b.x);
            bottom = std::min({bottom, edge.a.y, edge.b.y});
            top = std::max({top, edge.a.y, edge.b.y});
        }
    }
    bool hides(const Box &box) const {
        if (!(box.left < box.right && box.bottom < box.top && box.near_z > 0)) return false;
        if (depth + 0.1f >= box.near_z || box.left <= left || box.right >= right ||
            box.top >= top || box.bottom <= bottom) return false;
        int winding = 0;
        for (auto [a,b,sign] : edges) {
            if (b.x < box.left || a.x > box.right) continue;
            // Restrict sloping edges to the horizontal extent of the query.
            if (b.x > a.x) {
                const float slope = (b.y-a.y)/(b.x-a.x);
                if (b.x > box.right) b.y = a.y + slope*(box.right-a.x);
                if (a.x < box.left) a.y += slope*(box.left-a.x);
            }
            if (std::min(a.y,b.y) > box.top + 1e-5f) {
                if (a.x <= box.left && b.x > box.left) winding += sign;
            } else if (std::max(a.y,b.y) >= box.bottom - 1e-5f) return false;
        }
        return winding != 0;
    }
};

// Subtract the projected opaque panels from a target rectangle. Keep
// uncovered pieces convex by splitting along one panel edge at a time.
// Exhausting the work or vertex budget leaves the object visible.
class PanelCoverage {
    struct Plane {
        float x,y,d;
        float distance(Point p) const { return x*p.x+y*p.y+d; }
    };
    struct Panel { Box box; std::array<Plane,4> sides; };
    struct Piece {
        Point v[16];
        int n=0;
        bool push(Point p) {
            if (n==16) return false;
            v[n++]=p;
            return true;
        }
    };
    static constexpr int cols=16, rows=10;
    std::array<std::vector<Panel>,cols*rows> cells;
    static int cell(float v,int n) { return std::min(n-1,int((std::clamp(v,-1.f,1.f)+1)*(.5f*n))); }
public:
    void clear() { for (auto &v:cells) v.clear(); }
    void add(const Patch &p) {
        if (p.edges.size()!=4 || p.left>=1 || p.right<=-1 || p.bottom>=1 || p.top<=-1) return;
        Panel q{{p.left,p.top,p.right,p.bottom,p.depth},{}};
        int i=0;
        for (auto [a,b,sign]:p.edges) {
            if (std::abs(sign)!=1) return;
            if (sign<0) std::swap(a,b);
            float dx=b.x-a.x,dy=b.y-a.y;
            // Shift every edge inward slightly to keep seams visible.
            q.sides[i++]={dy,-dx,dx*a.y-dy*a.x-.00004f*(std::abs(dx)+std::abs(dy))};
        }
        for (int y=cell(p.bottom-.06f,rows);y<=cell(p.top+.06f,rows);++y)
            for (int x=cell(p.left-.05f,cols);x<=cell(p.right+.05f,cols);++x)
                cells[y*cols+x].push_back(q);
    }
    bool hides(const Box &b) const {
        if (b.left< -1 || b.right>1 || b.bottom< -1 || b.top>1 || !(b.left<b.right && b.bottom<b.top && b.near_z>0)) return false;
        // Start from the cell at the centre. Any set of panels that
        // covers the full box proves invisibility, even if other panels
        // nearby are missing from this cell.
        int x=cell((b.left+b.right)*.5f,cols),y=cell((b.bottom+b.top)*.5f,rows);
        const auto &list=cells[y*cols+x];
        Piece rect{{{b.left,b.bottom},{b.right,b.bottom},{b.right,b.top},{b.left,b.top}},4};
        int budget=32;
        return covered(list,0,rect,b.near_z,budget,0);
    }
private:
    static bool covered(const std::vector<Panel> &panels,size_t start,Piece piece,float depth,int &budget,int level) {
        if (level>12) return false;
        for (size_t i=start;i<panels.size();++i) {
            const auto &q=panels[i];
            if (q.box.near_z+.2f>=depth) continue;
            if (--budget<0) return false;
            bool separate=false,complete=true;
            for (auto plane:q.sides) {
                int inside=0;
                for (int j=0;j<piece.n;++j) inside+=plane.distance(piece.v[j])>0;
                if (!inside) { separate=true; break; }
                complete &= inside==piece.n;
            }
            if (separate) continue;
            if (complete) return true;
            for (auto plane:q.sides) {
                Piece in,out;
                Point a=piece.v[piece.n-1];
                float da=plane.distance(a);
                for (int j=0;j<piece.n;++j) {
                    auto b=piece.v[j];
                    float db=plane.distance(b);
                    if ((da>0)!=(db>0)) {
                        float t=da/(da-db);
                        Point mid{a.x+t*(b.x-a.x),a.y+t*(b.y-a.y)};
                        if (!in.push(mid) || !out.push(mid)) return false;
                    }
                    if (!(db>0 ? in : out).push(b)) return false;
                    a=b;
                    da=db;
                }
                if (out.n && !covered(panels,i+1,out,depth,budget,level+1)) return false;
                if (!in.n) return true;
                piece=in;
            }
            return true;
        }
        return false;
    }
};
}
