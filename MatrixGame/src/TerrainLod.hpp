// MatrixGame - licensed under GPLv2 or any later version.
#pragma once
#include <array>
#include <cmath>
#include <vector>

namespace TerrainLod {
// Collapse independent closed fans. An open fan is a chunk edge, material seam or hole.
// Every replacement triangle must keep its winding. Retain the original UVs and heights.
template<class Vertex>
std::vector<unsigned short> reduce(const Vertex *vertices,int n,const unsigned short *src,int count) {
    using Index=unsigned short;
    struct Fan {
        int size=0;
        std::array<int,8> corners{};
        bool locked=false;
    };
    if (count<12 || count%3 || n<4 || n>65536) return {};
    std::vector<Fan> fans(n);
    for (int i=0;i<count;++i) {
        if (src[i]>=n) return {};
        auto &f=fans[src[i]];
        if (f.size==8) f.locked=true;
        else f.corners[f.size++]=i;
    }
    auto next=[&](int i,int offset){return src[i-i%3+(i+offset)%3];};
    auto area=[&](int i,int j,int k) {
        const auto &a=vertices[i].ivd.v,&b=vertices[j].ivd.v,&c=vertices[k].ivd.v;
        return (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
    };
    std::vector<Index> out(src,src+count);
    int removed=0;
    for (int i=0;i<n;++i) {
        auto &f=fans[i];
        if (f.locked || f.size<3) continue;
        const int a=next(f.corners[0],1),b=next(f.corners[0],2);
        float det=area(i,a,b);
        if (!(std::abs(det)>1e-5f)) continue;
        int cursor=a,seen=0;
        const auto &p=vertices[i];
        for (int j=0;j<f.size;++j) {
            int k=0;
            while (k<f.size && next(f.corners[k],1)!=cursor) ++k;
            if (k==f.size || (seen&(1<<k))) break;
            const auto &v=vertices[cursor];
            if (v.ivd.v.z!=p.ivd.v.z || v.ivd.defcol!=p.ivd.defcol) break;
            float u=area(i,cursor,b)/det,w=area(i,a,cursor)/det;
            auto affine=[&](float origin,float x,float y,float value) {
                return std::abs(origin+u*(x-origin)+w*(y-origin)-value)<1e-6f;
            };
            bool valid=true;
            for (int t=0;t<2;++t) {
                auto x=vertices[a].tc[t],y=vertices[b].tc[t];
                valid &= affine(p.tc[t].u,x.u,y.u,v.tc[t].u) && affine(p.tc[t].v,x.v,y.v,v.tc[t].v);
            }
            if (!valid) break;
            int dest=next(f.corners[k],2);
            if (!(area(i,cursor,dest)*det>0)) break;
            seen|=1<<k;
            cursor=dest;
        }
        if (cursor!=a || seen!=(1<<f.size)-1) continue;
        for (int j=0;j<f.size;++j) {
            int target=next(f.corners[j],1);
            bool valid=true;
            for (int k=0;k<f.size;++k) {
                int x=next(f.corners[k],1),y=next(f.corners[k],2);
                if (target!=x && target!=y && !(area(target,x,y)*det>0)) valid=false;
            }
            if (!valid) continue;
            for (int k=0;k<f.size;++k) {
                out[f.corners[k]]=Index(target);
                fans[next(f.corners[k],1)].locked=true;
            }
            removed+=6;
            break;
        }
    }
    if (!removed || removed<count/20) return {};
    int used=0;
    for (int i=0;i<count;i+=3) {
        auto a=out[i],b=out[i+1],c=out[i+2];
        if (a==b || b==c || a==c) continue;
        out[used++]=a; out[used++]=b; out[used++]=c;
    }
    out.resize(used);
    return out;
}
}
