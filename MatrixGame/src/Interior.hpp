// MatrixGame - licensed under GPLv2 or any later version.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <unordered_map>
#include <vector>

namespace Interior {
using Point = std::array<double,3>;
using Face = std::array<unsigned short,3>;
using Mask = std::vector<unsigned short>;
inline Point sub(Point a, Point b) { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
inline double dot(Point a, Point b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
struct Bounds {
    Point lo{1e30,1e30,1e30}, hi{-1e30,-1e30,-1e30};
    void add(Point p) {
        for (int k=0;k<3;++k) {
            lo[k]=std::min(lo[k],p[k]);
            hi[k]=std::max(hi[k],p[k]);
        }
    }
    bool overlaps(const Bounds &b) const {
        for (int k=0;k<3;++k) if (hi[k]<b.lo[k] || lo[k]>b.hi[k]) return false;
        return true;
    }
};

// A balanced tree of current world bounds. Leaves refer to this view only.
struct Tree {
    struct Leaf { Bounds box; size_t index; };
    struct Node { Bounds box; size_t first, end, right; };
    std::vector<Leaf> leaves;
    std::vector<Node> nodes;
    size_t build(size_t first, size_t end) {
        size_t id=nodes.size();
        Bounds b;
        for (size_t i=first;i<end;++i) { b.add(leaves[i].box.lo); b.add(leaves[i].box.hi); }
        nodes.push_back({b,first,end,0});
        if (end-first>8) {
            auto extent=sub(b.hi,b.lo);
            int k=int(std::max_element(extent.begin(),extent.end())-extent.begin());
            auto mid=(first+end)/2;
            std::nth_element(leaves.begin()+first,leaves.begin()+mid,leaves.begin()+end,
                [k](const Leaf &a,const Leaf &b) {
                    return a.box.lo[k]+a.box.hi[k]<b.box.lo[k]+b.box.hi[k];
                });
            build(first,mid);
            nodes[id].right=build(mid,end);
        }
        return id;
    }
    template<class F> void query(const Bounds &b, F &&visit, size_t id=0) const {
        if (nodes.empty() || !nodes[id].box.overlaps(b)) return;
        const auto &n=nodes[id];
        if (n.right) { query(b,visit,id+1); query(b,visit,n.right); }
        else for (size_t i=n.first;i<n.end;++i)
            if (leaves[i].box.overlaps(b)) visit(leaves[i].index);
    }
};

inline Point cross(Point u,Point v) {
    return {u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]};
}
struct Triangle {
    Point a,b,c;
    Point normal() const { return cross(sub(b,a),sub(c,a)); }
    std::array<Point,3> edges() const { return {sub(b,a),sub(c,b),sub(a,c)}; }
    bool separated(const Triangle &other,double margin) const {
        auto gap=[&](Point axis) {
            double x=dot(axis,a),y=dot(axis,b),z=dot(axis,c);
            double u=dot(axis,other.a),v=dot(axis,other.b),w=dot(axis,other.c);
            double d=std::max(std::min({x,y,z})-std::max({u,v,w}),std::min({u,v,w})-std::max({x,y,z}));
            return d>0 && d*d>margin*margin*dot(axis,axis);
        };
        if (gap(other.normal()) || gap(normal())) return true;
        for (auto e:edges()) for (auto f:other.edges()) if (gap(cross(e,f))) return true;
        return false;
    }
};

// Alpha testing can be enabled on completely opaque DXT1 textures.
// In three-colour blocks only selector 3 represents a transparent texel.
inline bool opaque_block(const unsigned char *block) {
    unsigned a=block[0]+256u*block[1],b=block[2]+256u*block[3];
    if (a>b) return true;
    for (int i=4;i<8;++i)
        if ((block[i] & (block[i]>>1) & 0x55)!=0) return false;
    return true;
}

// Close a single rim for volume tests only. Assume the underside is buried.
struct Kernel {
    std::vector<Triangle> surface;
    size_t real=0;
    void build(const std::vector<Point> &v,const std::vector<Face> &faces) {
        surface.clear();
        real=0;
        if (faces.size()<4 || faces.size()>512) return;
        std::map<std::pair<Point,Point>,unsigned> edges;
        std::vector<Triangle> result;
        for (auto f:faces) {
            for (auto i:f) {
                if (i>=v.size()) return;
                for (auto x:v[i]) if (!std::isfinite(x)) return;
            }
            for (int i=0;i<3;++i)
                if (++edges[{v[f[i]],v[f[(i+1)%3]]}]!=1) return;
            result.push_back({v[f[0]],v[f[1]],v[f[2]]});
        }
        std::map<Point,Point> rim;
        Point center{};
        for (auto &[edge,count]:edges) {
            if (edges.contains({edge.second,edge.first})) continue;
            if (!rim.emplace(edge.second,edge.first).second) return;
            for (int k=0;k<3;++k) center[k]+=edge.second[k];
        }
        if (!rim.empty()) {
            if (rim.size()<3 || rim.size()>32) return;
            for (auto &x:center) x/=rim.size();
            Point first=rim.begin()->first,at=first;
            while (!rim.empty()) {
                auto i=rim.find(at);
                if (i==rim.end()) return;
                result.push_back({at,i->second,center});
                at=i->second;
                rim.erase(i);
            }
            if (at!=first) return;
        }
        for (auto &t:result) if (!(dot(t.normal(),t.normal())>1e-14)) return;
        real=faces.size();
        surface.swap(result);
    }
    bool valid() const { return !surface.empty(); }
    // Signed ray crossings. Reject ambiguous intersections at edges or vertices.
    bool inside(Point p) const {
        constexpr Point ray{.274897,.537163,1};
        int winding=0;
        for (auto &t:surface) {
            auto u=sub(t.b,t.a),v=sub(t.c,t.a),q=sub(p,t.a),n=cross(u,v);
            double det=dot(n,ray);
            if (std::abs(det)<1e-10*std::sqrt(dot(n,n))) return false;
            if (-dot(q,n)/det<0) continue;
            double x=dot(cross(q,v),ray)/det,y=dot(cross(u,q),ray)/det;
            if (x< -1e-7 || y< -1e-7 || x+y>1.0000001) continue;
            if (x<1e-7 || y<1e-7 || x+y>.9999999) return false;
            winding+=det>0?1:-1;
        }
        return winding>0;
    }
    bool contains(const Triangle &t,double margin) const {
        for (auto &s:surface) if (!t.separated(s,margin)) return false;
        return inside(t.a);
    }
};
inline uint64_t hash(const void *data,size_t bytes,uint64_t h=14695981039346656037ull) {
    auto *p=static_cast<const unsigned char *>(data);
    while(bytes--) h=(h^*p++)*1099511628211ull;
    return h;
}

// Store face numbers only, never pointers, raw vertex buffers or executable data.
struct Cache {
    static constexpr unsigned limit=32768, maxFaces=8192, legacy=0x50424f02, version=0x50424f03;
    // Most pairs have no hidden faces. Keep their keys together on disk and in memory.
    std::vector<uint64_t> emptyKeys;
    size_t size() const { return pairs.size()+emptyKeys.size(); }
    bool knownEmpty(uint64_t key) const {
        return std::binary_search(emptyKeys.begin(),emptyKeys.end(),key);
    }
    std::unordered_map<uint64_t,Mask> pairs;
    std::filesystem::path path;
    unsigned loaded=0, bytes=0;
    bool dirty=false;
    void open(const std::filesystem::path &file) {
        pairs.clear();
        emptyKeys.clear();
        loaded=bytes=0;
        dirty=false;
        path=file;
        std::ifstream in(path,std::ios::binary);
        auto read=[&](auto &x){return bool(in.read(reinterpret_cast<char*>(&x),sizeof(x)));};
        unsigned tag=0;
        if (!read(tag) || (tag!=version && tag!=legacy)) return;
        if (tag==version) {
            unsigned count;
            uint64_t sum;
            if (!read(count) || count>limit || !read(sum)) return;
            std::vector<uint64_t> keys(count);
            const size_t length=count*sizeof(uint64_t);
            if (count && !in.read(reinterpret_cast<char*>(keys.data()),length)) return;
            if (hash(keys.data(),length,version)!=sum || !std::is_sorted(keys.begin(),keys.end())) return;
            emptyKeys.swap(keys);
            bytes=20*count; // Keep the original logical cache budget.
        }
        while(size()<limit && bytes<8*1024*1024) {
            uint64_t key,sum;
            unsigned n;
            if (!read(key) || !read(n) || n>maxFaces || !read(sum)) break;
            if (tag==version && !n) break;
            Mask m(n);
            if (n && !in.read(reinterpret_cast<char*>(m.data()),n*2)) break;
            if (hash(m.data(),n*2,key)!=sum || !std::is_sorted(m.begin(),m.end())) break;
            if (m.empty()) emptyKeys.push_back(key);
            else pairs.emplace(key,std::move(m));
            bytes+=20+n*2;
        }
        if (tag==legacy && !emptyKeys.empty()) {
            std::sort(emptyKeys.begin(),emptyKeys.end());
            dirty=true; // Migrate on normal map teardown, outside the draw loop.
        }
        loaded=size();
    }
    void save() {
        if (!dirty || path.empty()) return;
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(),ec);
        if (ec) return;
        auto tmp=path;
        tmp+=".tmp";
        std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
        if (!out) return;
        auto write=[&](auto x){out.write(reinterpret_cast<const char*>(&x),sizeof(x));};
        write(version);
        auto keys=emptyKeys;
        for (const auto &[key,m]:pairs) if (m.empty()) keys.push_back(key);
        std::sort(keys.begin(),keys.end());
        const size_t length=keys.size()*sizeof(uint64_t);
        write(unsigned(keys.size()));
        write(hash(keys.data(),length,version));
        if (length) out.write(reinterpret_cast<const char*>(keys.data()),length);
        for (auto &[key,m]:pairs) {
            if (m.empty()) continue;
            write(key); write(unsigned(m.size())); write(hash(m.data(),m.size()*2,key));
            if (!m.empty()) out.write(reinterpret_cast<const char*>(m.data()),m.size()*2);
        }
        out.close();
        if (out) std::filesystem::rename(tmp,path,ec);
        if (!out || ec) std::filesystem::remove(tmp,ec);
        dirty=false;
    }
};
}
