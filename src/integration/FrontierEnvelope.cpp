#include "FrontierEnvelope.h"
#include <array>
#include <cmath>
#include <limits>

namespace demo::host::geometry {
namespace {
using Point=glm::dvec3;
double squared(Point x) {return glm::dot(x,x);}

struct Face {
    std::array<Point,3> p;
    Point middle,low,high;
    explicit Face(Point a,Point b,Point c)
        :p{a,b,c},middle((a+b+c)/3.),low(glm::min(a,glm::min(b,c))),high(glm::max(a,glm::max(b,c))) {}

    // Each returned distance has a witness on this very face. Collinear
    // triangles and coincident vertices are covered by the edge tests.
    double distance2(Point x) const {
        const auto ab=p[1]-p[0],ac=p[2]-p[0],ax=x-p[0];
        const auto normal=glm::cross(ab,ac);
        const auto denom=squared(normal);
        if(denom>0) {
            double u=glm::dot(glm::cross(ax,ac),normal)/denom;
            double v=glm::dot(glm::cross(ab,ax),normal)/denom;
            if(u>=0 && u<=1 && v>=0 && v<=1-u)return squared(ax-u*ab-v*ac);
        }
        double best=squared(ax);
        for(int i=0;i<3;++i) {
            auto edge=p[(i+1)%3]-p[i],dx=x-p[i];
            const double len=squared(edge);
            if(len>0)best=std::min(best,squared(dx-edge*std::clamp(glm::dot(dx,edge)/len,0.,1.)));
        }
        return best;
    }
};

struct Tree {
    struct Range {
        Point low,high;
        uint32_t first,end,left{},right{};
    };
    std::vector<Face> faces;
    std::vector<Range> nodes;
    Tree(std::span<const uint32_t> indices,std::span<const glm::vec3> points) {
        faces.reserve(indices.size()/3);
        for(size_t i=0;i<indices.size();i+=3)
            faces.emplace_back(points[indices[i]],points[indices[i+1]],points[indices[i+2]]);
        nodes.reserve(faces.size()*2);
        build(0,uint32_t(faces.size()));
    }
    uint32_t build(uint32_t first,uint32_t end) {
        const auto id=uint32_t(nodes.size());
        auto& r=nodes.emplace_back();
        r.first=first;r.end=end;
        r.low=faces[first].low;r.high=faces[first].high;
        for(auto i=first+1;i<end;++i) {
            r.low=glm::min(r.low,faces[i].low);
            r.high=glm::max(r.high,faces[i].high);
        }
        if(end-first>6) {
            auto d=r.high-r.low;
            int axis=d.x>=d.y?0:1;
            if(d.z>d[axis])axis=2;
            auto mid=(first+end)/2;
            std::nth_element(faces.begin()+first,faces.begin()+mid,faces.begin()+end,
                             [axis](const Face& a,const Face& b){return a.middle[axis]<b.middle[axis];});
            r.left=build(first,mid);r.right=build(mid,end);
        }
        return id;
    }
    double lower(uint32_t id,Point p) const {
        const auto& r=nodes[id];
        return squared(p-glm::clamp(p,r.low,r.high));
    }
    // For a given target triangle, matching all three vertices gives an
    // affine map of the entire source triangle into its convex hull. Its
    // largest displacement cannot exceed the largest vertex displacement.
    // Keep the tightest such certificate. Pruning can only make it looser.
    double fit(uint32_t id,const Face& x,double best,double stop) const {
        const auto& r=nodes[id];
        if(!r.left) {
            for(auto i=r.first;i<r.end && best>stop;++i) {
                const auto& y=faces[i];
                if(squared(x.middle-glm::clamp(x.middle,y.low,y.high))>=best)continue;
                double cost=0.;
                for(auto p:x.p) {
                    cost=std::max(cost,y.distance2(p));
                    if(cost>=best)break;
                }
                best=std::min(best,cost);
            }
        } else {
            auto a=r.left,b=r.right;
            auto da=lower(a,x.middle),db=lower(b,x.middle);
            if(da>db){std::swap(a,b);std::swap(da,db);}
            if(da<best)best=fit(a,x,best,stop);
            if(db<best && best>stop)best=fit(b,x,best,stop);
        }
        return best;
    }

    double bound(const Tree& from,double error) const {
        for(const auto& f:from.faces)error=std::max(error,fit(0,f,std::numeric_limits<double>::max(),error));
        return error;
    }
};
} // namespace

float envelope(std::span<const uint32_t> fine,std::span<const uint32_t> coarse,
               std::span<const glm::vec3> positions,float inherited) {
    if(std::equal(fine.begin(),fine.end(),coarse.begin(),coarse.end()))return inherited;
    Tree a(fine,positions),b(coarse,positions);
    const double delta=std::sqrt(a.bound(b,b.bound(a,0.)));
    const auto extent=glm::max(glm::abs(a.nodes[0].low),glm::abs(a.nodes[0].high));
    // Outward rounding, including the double precision witness calculation.
    const double pad=128*std::numeric_limits<double>::epsilon()*std::max({extent.x,extent.y,extent.z});
    return std::nextafter(float(double(inherited)+delta+pad),std::numeric_limits<float>::infinity());
}
} // namespace demo::host::geometry
