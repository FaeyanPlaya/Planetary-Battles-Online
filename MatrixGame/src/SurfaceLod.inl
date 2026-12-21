// MatrixGame - licensed under GPLv2 or any later version.
// Included inside AutoLod. Reconstruct the source UV map on a new triangulation
// of one vertex's neighbourhood. Retain the original vertex stream for instancing.
namespace Surface {
using Interior::Point;
using Interior::sub;
using Interior::dot;
using Interior::cross;
struct UV {
    double u,v;
    bool operator==(const UV &) const = default;
};
inline double area(UV a, UV b, UV c) {
    return (b.u-a.u)*(c.v-a.v)-(b.v-a.v)*(c.u-a.u);
}
inline Point lerp(Point a, Point b, double t) {
    for (int i=0; i<3; ++i) a[i]+=(b[i]-a[i])*t;
    return a;
}
inline double distance2(Point a, Point b) { return dot(sub(a,b),sub(a,b)); }
struct Corner {
    unsigned index, position;
    Point p;
    UV uv;
};
struct Sector {
    unsigned face;
    Corner center, a, b;
    Point normal;
};
struct Patch {
    double error2;
    std::vector<unsigned> faces, indices;
};

// Compare both piecewise affine maps UV -> world. On each cell of their
// overlay the maximum deviation is attained at a vertex: the old centre,
// a shared boundary vertex (zero), or a crossing of old and new diagonals.
inline double deviation(const std::vector<Sector> &ring, unsigned pivot, double limit) {
    const auto &c=ring.front().center;
    const auto &p=ring[pivot].a;
    const double sign=area(c.uv,ring[0].a.uv,ring[0].b.uv)>0 ? 1 : -1;
    double worst=0;
    bool covered=false;
    for (unsigned j=1; j+1<ring.size(); ++j) {
        const auto &s=ring[(pivot+j)%ring.size()];
        const auto &a=s.a, &b=s.b;
        const double det=area(p.uv,a.uv,b.uv);
        if (!(det*sign>1e-14)) return limit;
        Point normal=cross(sub(a.p,p.p),sub(b.p,p.p));
        double d=dot(normal,s.normal);
        if (!(d>0) || d*d<.81*dot(normal,normal)*dot(s.normal,s.normal)) return limit;
        const double u=area(p.uv,c.uv,b.uv)/det, v=area(p.uv,a.uv,c.uv)/det;
        if (u>=-1e-8 && v>=-1e-8 && u+v<=1.00000001) {
            Point projected=p.p;
            for (int k=0; k<3; ++k) projected[k]+=(a.p[k]-p.p[k])*u+(b.p[k]-p.p[k])*v;
            worst=std::max(worst,distance2(projected,c.p));
            covered=true;
        }
        if (j==1) continue; // boundary edge
        for (auto &old:ring) {
            const auto &q=old.a;
            double x=area(p.uv,a.uv,c.uv), y=area(p.uv,a.uv,q.uv);
            double z=area(c.uv,q.uv,p.uv), w=area(c.uv,q.uv,a.uv);
            if (x*y>=0 || z*w>=0) continue;
            worst=std::max(worst,distance2(lerp(c.p,q.p,x/(x-y)),lerp(p.p,a.p,z/(z-w))));
        }
        if (worst>=limit) return limit;
    }
    return covered ? worst : limit;
}

template<class Vertex>
std::vector<Patch> reconstruct(const Vertex *vertices, size_t count, const std::vector<unsigned> &src,
                               const std::map<std::array<float,3>,unsigned> &positions, float scale) {
    std::vector<Corner> corners(count);
    std::vector<std::vector<unsigned>> incident(count);
    for (unsigned i=0; i<count; ++i) {
        auto &v=vertices[i];
        corners[i]={i,positions.at({v.v.x,v.v.y,v.v.z}),{v.v.x,v.v.y,v.v.z},{v.tu,v.tv}};
    }
    for (unsigned i=0; i<src.size(); ++i) incident[corners[src[i]].position].push_back(i);
    std::vector<Patch> patches;
    std::vector<Sector> ring;
    for (auto &fan:incident) {
        if (fan.size()<3 || fan.size()>12) continue;
        ring.clear();
        for (unsigned i:fan) {
            const auto &c=corners[src[i]], &a=corners[src[i-i%3+(i+1)%3]], &b=corners[src[i-i%3+(i+2)%3]];
            ring.push_back({i/3,c,a,b,cross(sub(a.p,c.p),sub(b.p,c.p))});
        }
        // Only a closed, consistently oriented disc in both geometry and UV space.
        // Match copies by position and UV, never by position alone.
        bool valid=true;
        double angle=0;
        const auto center=ring[0].center.uv;
        for (unsigned j=0; j<ring.size(); ++j) {
            auto &s=ring[j];
            if (j) {
                unsigned k=j;
                while (k<ring.size() && ring[k].a.position!=ring[j-1].b.position) ++k;
                if (k==ring.size()) { valid=false; break; }
                std::swap(s,ring[k]);
            }
            if (!(dot(s.normal,s.normal)>0) || s.center.uv!=center || (j && s.a.uv!=ring[j-1].b.uv)) { valid=false; break; }
            for (unsigned k=0; k<j; ++k) if (s.a.position==ring[k].a.position) valid=false;
            double det=area(center,s.a.uv,s.b.uv);
            if (std::abs(det)<1e-14 || det*area(center,ring[0].a.uv,ring[0].b.uv)<=0) { valid=false; break; }
            angle+=std::atan2(det,(s.a.uv.u-center.u)*(s.b.uv.u-center.u)+(s.a.uv.v-center.v)*(s.b.uv.v-center.v));
        }
        if (!valid || ring.back().b.position!=ring.front().a.position || ring.back().b.uv!=ring.front().a.uv ||
            std::abs(std::abs(angle)-6.28318530718)>1e-5) continue;
        double best=double(scale)*scale*.03*.03;
        unsigned pivot=ring.size();
        for (unsigned j=0; j<ring.size(); ++j) {
            // A diagonal already present on a different sheet would create
            // a non-manifold edge (e.g. simplifying the tip of a tetrahedron).
            bool collision=false;
            const auto &edges=incident[ring[j].a.position];
            if (edges.size()>32) continue;
            for (unsigned k=2; k+1<ring.size(); ++k) {
                unsigned other=ring[(j+k)%ring.size()].a.position;
                for (auto i:edges)
                    if (corners[src[i-i%3+(i+1)%3]].position==other ||
                        corners[src[i-i%3+(i+2)%3]].position==other) collision=true;
            }
            if (collision) continue;
            double e=deviation(ring,j,best);
            if (e<best) { best=e; pivot=j; }
        }
        if (pivot==ring.size()) continue;
        Patch patch{best,{},{}};
        for (auto &s:ring) patch.faces.push_back(s.face);
        const auto &root=ring[pivot];
        const auto &prev=ring[(pivot+ring.size()-1)%ring.size()];
        for (unsigned j=1; j+1<ring.size(); ++j) {
            const auto &s=ring[(pivot+j)%ring.size()];
            // Keep the boundary edge's original UV/normal pair. For the new
            // diagonal choose the source copy facing the new triangle.
            auto normal=cross(sub(s.a.p,root.a.p),sub(s.b.p,root.a.p));
            auto score=[&](Point n){return dot(normal,n)/std::sqrt(dot(n,n));};
            unsigned index=score(root.normal)>=score(prev.normal) ? root.a.index : prev.b.index;
            patch.indices.insert(patch.indices.end(),{index,s.a.index,s.b.index});
        }
        patches.push_back(std::move(patch));
    }
    std::stable_sort(patches.begin(),patches.end(),[](auto &a,auto &b){return a.error2<b.error2;});
    return patches;
}
} // namespace Surface
