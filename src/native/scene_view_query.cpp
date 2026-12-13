#include "scene_view_query.hpp"
#include "client_discovery.hpp"
#include "guarded_read.hpp"
#include "memory_reader.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <windows.h>

namespace xi12::native {
using namespace DirectX;
namespace {
XMVECTOR load(const XMFLOAT3 &v) { return XMLoadFloat3(&v); }
float dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a,b)); }
// A snapshot touches tens of thousands of records in a few allocation
// regions. Reuse VirtualQuery results only during that single snapshot;
// the per-frame refresh reads under a structured exception guard instead.
struct SnapshotRegions {
    std::map<uintptr_t,uintptr_t> ranges;
    uintptr_t last_base=0,last_end=0;   // consecutive records are mostly in one region
    bool region(uintptr_t address,uintptr_t &base,uintptr_t &end) {
        if(address>=last_base && address<last_end) {base=last_base;end=last_end;return true;}
        auto i=ranges.upper_bound(address);
        if(i!=ranges.begin()) {--i;if(address<i->second){base=last_base=i->first;end=last_end=i->second;return true;}}
        MEMORY_BASIC_INFORMATION info{};
        if(!VirtualQuery(reinterpret_cast<const void *>(address),&info,sizeof info) || info.State!=MEM_COMMIT || (info.Protect&(PAGE_NOACCESS|PAGE_GUARD))) return false;
        base=uintptr_t(info.BaseAddress);end=base+uintptr_t(info.RegionSize);
        if(end<=address) return false;
        ranges.emplace(base,end);last_base=base;last_end=end;return true;
    }
    bool contains(uintptr_t address,size_t bytes) {
        if(!address || bytes>UINTPTR_MAX-address) return false;
        const auto limit=address+bytes;
        while(address<limit) {uintptr_t base=0,end=0;if(!region(address,base,end))return false;address=(std::min)(end,limit);}
        return true;
    }
};
// Open-addressed map from a nonzero key to an index: the snapshot looks up tens of thousands of cell entries, and the
// node allocations of std::unordered_map were a large share of its time.
class IndexMap {
public:
    // The index kept for `key`, or `value` kept as its index now (second: true).
    std::pair<uint32_t,bool> insert(uint64_t key,uint32_t value) {
        if((used_+1)*2>keys_.size()) grow();
        for(size_t i=slot(key);;i=(i+1)&(keys_.size()-1)) {
            if(keys_[i]==key) return {values_[i],false};
            if(!keys_[i]) {keys_[i]=key;values_[i]=value;++used_;return {value,true};}
        }
    }
private:
    std::vector<uint64_t> keys_;
    std::vector<uint32_t> values_;
    size_t used_=0;
    size_t slot(uint64_t key) const { return size_t((key*0x9E3779B97F4A7C15ull)>>32)&(keys_.size()-1); }
    void grow() {
        std::vector<uint64_t> keys(keys_.empty()?1024:keys_.size()*2); std::vector<uint32_t> values(keys.size());
        keys.swap(keys_); values.swap(values_);
        for(size_t i=0;i<keys.size();++i) if(keys[i])
            for(size_t j=slot(keys[i]);;j=(j+1)&(keys_.size()-1)) if(!keys_[j]) {keys_[j]=keys[i];values_[j]=values[i];break;}
    }
};

SceneViewResult segment(const SceneViewGrid &grid, const XMFLOAT3 &start, float end_y) {
    SceneViewResult result{};
    if (grid.width <= 0 || grid.height <= 0 || grid.cell_start.size() != size_t(grid.width)*grid.height+1) return result;
    const int col = int((start.x + grid.origin_x)/4.f), row = int((start.z + grid.origin_z)/4.f);
    if (col < 0 || col >= grid.width || row < 0 || row >= grid.height) return result;
    const XMFLOAT3 end{start.x,end_y,start.z};
    float nearest = std::numeric_limits<float>::infinity(), nearest_list = nearest;
    for (int z=(std::max)(0,row-grid.radius);z<=(std::min)(grid.height-1,row+grid.radius);++z)
        for (int x=(std::max)(0,col-grid.radius);x<=(std::min)(grid.width-1,col+grid.radius);++x) {
            const size_t cell=size_t(z)*grid.width+x;
            for (uint32_t e=grid.cell_start[cell];e<grid.cell_start[cell+1] && e<grid.entries.size();++e) {
                const auto &entry=grid.entries[e];
                if (entry.collision >= grid.collisions.size()) continue;
                const auto &pair=grid.collisions[entry.collision];
                if(pair.object>=grid.objects.size() || pair.geometry>=grid.geometries.size()) continue;
                const auto &object=grid.objects[pair.object];
                if (object.min_y > (std::max)(start.y,end.y) || object.max_y < (std::min)(start.y,end.y) || object.subarea == grid.excluded_subarea) continue;
                const auto inverse=XMLoadFloat4x4(&object.inverse), world=XMLoadFloat4x4(&object.world);
                const auto a=XMVector3Transform(load(start),inverse), b=XMVector3Transform(load(end),inverse), direction=b-a;
                for (const auto &triangle : grid.geometries[pair.geometry]) {
                    const auto p0=load(triangle.a), n=load(triangle.normal);
                    const float denominator=dot(n,direction);
                    if (denominator == 0) continue;
                    const float t=dot(n,p0-a)/denominator;
                    if (t < 0 || t >= 1) continue;
                    const auto point=a+direction*t;
                    XMFLOAT3 hit;XMStoreFloat3(&hit,point);
                    if(!scene_view_contains(triangle,hit)) continue;
                    const auto delta=load(start)-XMVector3Transform(point,world);
                    const float distance=dot(delta,delta);
                    if (distance < nearest) { nearest=distance; result.hit=true; }
                    if (!entry.no_list && distance < nearest_list) { nearest_list=distance; result.list=object.list; }
                }
            }
        }
    return result;
}
}
bool scene_view_contains(const SceneViewTriangle &triangle,const XMFLOAT3 &point) {
    const auto p=load(point), n=-load(triangle.normal);
    const auto edge=[&](const XMFLOAT3 &from,const XMFLOAT3 &to) {
        const auto a=load(from),b=load(to);XMFLOAT3 components;
        XMStoreFloat3(&components,XMVectorMultiply(XMVector3Cross(b-a,p-a),n));
        return components.x>=-0.0001f && components.y>=-0.0001f && components.z>=-0.0001f;
    };
    return edge(triangle.a,triangle.b) && edge(triangle.b,triangle.c) && edge(triangle.c,triangle.a);
}
const char *discover_scene_view_layout(ClientText text,SceneViewLayout &out) {
    const auto producer=text.find("83 EC 0C 56 8B F1 8D 8E ?? ?? ?? ?? E8 ?? ?? ?? ?? 89 86 ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0");
    const auto probe=text.find("81 EC B8 00 00 00 53 55 8B E9 33 C0 56 57 8B 4D ?? 89 6C 24 1C 3B C8 89 85 ?? ?? ?? ?? 89 85 ?? ?? ?? ??");
    if (!producer || !probe) return "view selection producer / collision probe unresolved";
    const auto getter=text.branch(producer+12);
    if (!text.matches(getter,"8B 81 ?? ?? ?? ?? C3") || rd<uint32_t>(getter+2)!=rd<uint32_t>(probe+25))
        return "view selection getter / collision result relationship unresolved";
    auto body=text; body.start=probe; body.size=0x6b7;
    if (!text.contains(probe,body.size)) return "collision probe extent unresolved";
    const auto cell=body.find("8B 46 ?? 8B 7E ?? 0F AF C2 03 C1 8B 04 87 85 C0 0F 84 ?? ?? ?? ?? 8D 70 04 8B 00 8B C8 8B D0 81 E1 FF 07 00 00 81 E2 00 08 00 00 F6 C4 20");
    const auto xyz=body.find("D9 45 ?? D8 06 D8 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B F8 85 FF 0F 8C ?? ?? ?? ?? 8B 6D ?? 3B FD");
    const auto z=body.find("D9 41 ?? D8 46 08 D8 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 33 D2 3B C2");
    const auto radius=body.find("8A 8E ?? ?? ?? ?? 84 C9 74 ?? 8D 4F FE");
    const auto min=body.find("D9 86 ?? ?? ?? ?? D8 5C 24 54 DF E0 25 00 41 00 00 0F 84");
    const auto max=body.find("D9 86 ?? ?? ?? ?? D8 5C 24 64 DF E0 F6 C4 05 0F 8B");
    const auto area=body.find("8B 8E ?? ?? ?? ?? 8B 42 04 3B C1");
    const auto list=body.find("8B 86 ?? ?? ?? ?? 8B 9C 24 D0 00 00 00 D9 5C 24 44 89 81 ?? ?? ?? ?? C6 44 24 13 01");
    const auto height=body.find("3B 46 ?? 0F 8D ?? ?? ?? ?? 8A 8E");
    const auto geometry=body.find("8B 6E 04 85 ED 0F 84 ?? ?? ?? ?? 8B 36 8B 7D 08 D9 86");
    const auto inverse=body.find("D9 46 60 D8 48 08 D9 46 50 D8 48 04 C7 44 24 50 00 00 00 00 DE C1 D9 00 D8 4E 40 DE C1 D8 46 70");
    const auto indices=body.find("66 8B 47 06 8B 55 04 25 FF 7F 00 00 8D 0C 40 8D 04 8A");
    const auto triangle_call=body.find("E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? D9 44 24 34 D8 4E 20");
    const auto triangle=text.find("83 EC 24 8B 4C 24 2C 53 56 57 8B 71 34 8B 79 30 8B 5C 24 34 D9 06 D8 27");
    const auto list_init=text.find("53 56 8B 74 24 0C 8B 4E ?? 85 C9 74 ?? 8B 46 ?? 33 DB 85 C0 7E ?? 57 8B 39 83 C1 04 85 FF 7E ?? 8B 01 83 C1 04 4F 8D 14 80 8D 14 D2 8D 04 50 8B 56 ?? 8D 04 82 89 41 FC");
    const auto distance=text.find("D9 41 ?? D8 A5 ?? ?? ?? ?? D9 41 ?? D8 A5 ?? ?? ?? ?? D9 41 ?? D8 A5 ?? ?? ?? ?? 8A 41 ?? 84 C0 D9 C0 D8 C9 D9 C2");
    const auto limit=text.find("D9 85 ?? ?? ?? ?? D8 89 ?? ?? ?? ?? D9 C9 DE D9 EB ?? D8 9D ?? ?? ?? ?? DF E0 25 00 41 00 00 0F 84");
    if (!cell || !xyz || !z || !radius || !min || !max || !area || !list || !height || !distance || !limit || !geometry || !inverse || !indices || !triangle_call || !triangle || !list_init)
        return "view collision grid / object field relationships unresolved";
    const auto scale=text.data_operand(xyz+7);
    const auto epsilon=text.data_operand(triangle+0x7f);
    if (rd<uint8_t>(probe+16)!=rd<uint8_t>(cell+5) || rd<uint8_t>(xyz+28)!=rd<uint8_t>(cell+2) ||
        rd<uint32_t>(list+19)!=rd<uint32_t>(getter+2) || !scale || scale!=text.data_operand(z+8) || rd<float>(scale)!=.25f ||
        !text.branch(xyz+11) || text.branch(xyz+11)!=text.branch(z+12) || text.branch(triangle_call)!=triangle ||
        !text.matches(triangle+0x79,"D9 44 24 24 D8 1D ?? ?? ?? ?? DF E0 F6 C4 05") ||
        !text.matches(triangle+0x21f,"C2 08 00") || !epsilon || rd<float>(epsilon)!=-0.0001f)
        return "view collision grid / object field relationships unresolved";
    SceneViewLayout l{};
    l.collision_owner=rd<uint32_t>(producer+8); l.selected_list=rd<uint32_t>(producer+19);
    l.grid=rd<uint8_t>(cell+5); l.width=rd<uint8_t>(cell+2); l.height=rd<uint8_t>(height+2);
    l.origin_x=rd<uint8_t>(xyz+2); l.origin_z=rd<uint8_t>(z+2); l.radius_mode=rd<uint32_t>(radius+2);
    l.object_min_y=rd<uint32_t>(min+2); l.object_max_y=rd<uint32_t>(max+2); l.object_subarea=rd<uint32_t>(area+2); l.object_list=rd<uint32_t>(list+2);
    l.camera_position=rd<uint32_t>(distance+5); l.placement_position=rd<uint8_t>(distance+2); l.own_flag=rd<uint8_t>(distance+29);
    l.distance_scale=rd<uint32_t>(limit+2); l.own_distance=rd<uint32_t>(limit+8); l.general_distance=rd<uint32_t>(limit+20);
    l.pool_list_count_field=rd<uint8_t>(list_init+15);l.pool_data_field=rd<uint8_t>(list_init+0x31);
    if(rd<uint32_t>(distance+14)!=l.camera_position+4 || rd<uint32_t>(distance+23)!=l.camera_position+8 ||
       rd<uint8_t>(distance+11)!=l.placement_position+4 || rd<uint8_t>(distance+20)!=l.placement_position+8 ||
       l.general_distance+4!=l.distance_scale || l.pool_data_field+4!=l.pool_list_count_field ||
       l.pool_list_count_field+4!=rd<uint8_t>(list_init+8)) return "view distance / camera / pool field relationships unresolved";
    out=l; return nullptr;
}
namespace {
// `readable`: the snapshot's own region cache, or the uncached question for the inspection build's one-off compare.
template<class Readable> bool native_members(Readable &&readable,uintptr_t list,uintptr_t pool,uint32_t count,uint32_t stride,std::vector<uint8_t> &out) {
    if(!stride) return false;
    std::vector<uint8_t> members(count,list?0:1);
    if(list) {
        if(!readable(list,4)) return false;
        const auto size=rd<uint32_t>(list);
        if(size>count || !readable(list+4,size_t(size)*4)) return false;
        for(uint32_t k=0;k<size;++k) {
            const auto p=rd<uintptr_t>(list+4+k*4);
            if(p<pool || p-pool>=uintptr_t(count)*stride || (p-pool)%stride) return false;
            members[(p-pool)/stride]=1;
        }
    }
    out=std::move(members);return true;
}
}
bool scene_view_native_members(uintptr_t list,uintptr_t pool,uint32_t count,uint32_t stride,std::vector<uint8_t> &out) {
    return native_members(readable,list,pool,count,stride,out);
}
bool scene_view_snapshot(uintptr_t owner,const SceneViewLayout &l,uintptr_t pool,uint32_t count,uint32_t stride,SceneViewGrid &out,const char **why) {
    const auto fail=[why](const char *reason) { if(why) *why=reason; return false; };
    SnapshotRegions memory;
    if (!owner || !stride || !memory.contains(owner+l.grid,4) || !memory.contains(owner+l.radius_mode,1) ||
        !memory.contains(owner+l.origin_x,8) || !memory.contains(owner+l.width,8)) return fail("collision owner unreadable");
    SceneViewGrid next;
    next.source=rd<uintptr_t>(owner+l.grid); next.width=rd<int32_t>(owner+l.width); next.height=rd<int32_t>(owner+l.height);
    next.origin_x=rd<float>(owner+l.origin_x);next.origin_z=rd<float>(owner+l.origin_z);
    if(next.width<=0 || next.height<=0 || uint64_t(next.width)*next.height>1048576) return fail("grid size out of range");
    if(!memory.contains(next.source,size_t(next.width)*next.height*4)) return fail("grid cells unreadable");
    if(count && !memory.contains(pool,size_t(count)*stride)) return fail("placement pool unreadable");
    const size_t cells=size_t(next.width)*next.height;
    next.cell_start.resize(cells+1);
    IndexMap lists,pairs,objects,geometries;
    // The zone's water. The object record in memory is the zone file's (its flags word at +0xa4, the camera list in
    // the word at +0xa8, the heights at +0xb4 and +0xb8, the sub-area at +0xbc): taken only where the fields the probe
    // names stand that way round the flags word.
    next.water_known=l.object_min_y>=0x10 && l.object_list+0xc==l.object_min_y && l.object_max_y==l.object_min_y+4 &&
        l.object_subarea==l.object_min_y+8;
    std::vector<float> levels;                 // each object's water level
    std::vector<std::vector<uint16_t>> wet;    // each shape's faces of surface type 9
    for(size_t cell=0;cell<cells;++cell) {
        next.cell_start[cell]=uint32_t(next.entries.size());
        auto node=rd<uintptr_t>(next.source+cell*4);
        // A chain that does not end (memory the game is rewriting) fails the snapshot instead of hanging it.
        for(unsigned nodes=0;node;++nodes) {
            if(nodes==1024 || next.entries.size()>(1u<<24)) return fail("a cell's chain does not end");
            if(!memory.contains(node,4)) return fail("a cell's chain unreadable");
            const auto head=rd<uint32_t>(node), n=head&0x7ff;
            if(!memory.contains(node+4,size_t(n)*8+4)) return fail("a cell's chain unreadable");
            for(uint32_t j=0;!(head&0x2000) && j<n;++j) {
                const auto object=rd<uintptr_t>(node+4+j*8), geom=rd<uintptr_t>(node+8+j*8);
                if(!geom) continue;
                if(!object) return fail("a shape without its object");
                const uint64_t key=(uint64_t(object)<<32)|uint32_t(geom);
                const auto pair=pairs.insert(key,uint32_t(next.collisions.size()));
                if(pair.second) {
                    const auto object_index=objects.insert(object,uint32_t(next.objects.size()));
                    if(object_index.second) {
                        if(!memory.contains(object,l.object_subarea+4)) return fail("a collision object unreadable");
                        SceneViewObject c; c.source=object;
                        c.world=rd<XMFLOAT4X4>(object);c.inverse=rd<XMFLOAT4X4>(object+0x40);
                        c.min_y=rd<float>(object+l.object_min_y);c.max_y=rd<float>(object+l.object_max_y);c.subarea=rd<uint32_t>(object+l.object_subarea);
                        const auto native_list=rd<uintptr_t>(object+l.object_list);
                        if(native_list) {
                            const auto list_index=lists.insert(native_list,uint32_t(next.lists.size()+1));
                            if(list_index.second) {
                                SceneViewList list;list.source=native_list;
                                if(!native_members([&](uintptr_t a,size_t n) { return memory.contains(a,n); },native_list,pool,count,stride,list.members)) return fail("a camera list outside the placement pool");
                                next.lists.push_back(std::move(list));
                            }
                            c.list=list_index.first;
                        }
                        levels.push_back(next.water_known ? scene_view_water_level(rd<uint32_t>(object+l.object_min_y-0x10)) : 0.f);
                        next.objects.push_back(std::move(c));
                    }
                    const auto geometry_index=geometries.insert(geom,uint32_t(next.geometries.size()));
                    if(geometry_index.second) {
                        if(!memory.contains(geom,16)) return fail("a collision shape unreadable");
                        const auto vertices=rd<uintptr_t>(geom), normals=rd<uintptr_t>(geom+4), triangles=rd<uintptr_t>(geom+8);
                        const auto triangle_count=rd<int16_t>(geom+12);
                        if(triangle_count<0 || (triangle_count && !memory.contains(triangles,size_t(triangle_count)*8))) return fail("a collision shape unreadable");
                        uint32_t max_vertex=0,max_normal=0;
                        for(int k=0;k<triangle_count;++k) {
                            const auto t=triangles+size_t(k)*8;
                            max_vertex=(std::max)({max_vertex,uint32_t(rd<uint16_t>(t)&0x7fff),uint32_t(rd<uint16_t>(t+2)&0x3fff),uint32_t(rd<uint16_t>(t+4)&0x3fff)});
                            max_normal=(std::max)(max_normal,uint32_t(rd<uint16_t>(t+6)&0x7fff));
                        }
                        if(triangle_count && (!memory.contains(vertices,size_t(max_vertex+1)*12) || !memory.contains(normals,size_t(max_normal+1)*12))) return fail("a collision shape unreadable");
                        std::vector<SceneViewTriangle> owned;owned.reserve(triangle_count); std::vector<uint16_t> faces;
                        for(int k=0;k<triangle_count;++k) {
                            const auto t=triangles+size_t(k)*8;
                            const auto a=rd<uint16_t>(t)&0x7fff,b=rd<uint16_t>(t+2)&0x3fff,d=rd<uint16_t>(t+4)&0x3fff,norm=rd<uint16_t>(t+6)&0x7fff;
                            owned.push_back({rd<XMFLOAT3>(vertices+size_t(a)*12),rd<XMFLOAT3>(vertices+size_t(b)*12),rd<XMFLOAT3>(vertices+size_t(d)*12),rd<XMFLOAT3>(normals+size_t(norm)*12)});
                            const unsigned kind=(rd<uint16_t>(t)>>15)|(rd<uint16_t>(t+2)>>15)<<1|(rd<uint16_t>(t+4)>>15)<<2|(rd<uint16_t>(t+6)>>15)<<3;
                            if(kind==9) faces.push_back(uint16_t(k));
                        }
                        next.geometries.push_back(std::move(owned)); wet.push_back(std::move(faces));
                    }
                    next.collisions.push_back({object_index.first,geometry_index.first});
                    if(next.water_known && next.water.size()<(1u<<20)) {
                        const auto world=XMLoadFloat4x4(&next.objects[object_index.first].world);
                        for(const uint16_t k:wet[geometry_index.first]) {
                            const auto &face=next.geometries[geometry_index.first][k];
                            SceneViewWater w; w.level=levels[object_index.first];
                            XMStoreFloat3(&w.a,XMVector3Transform(load(face.a),world)); XMStoreFloat3(&w.b,XMVector3Transform(load(face.b),world));
                            XMStoreFloat3(&w.c,XMVector3Transform(load(face.c),world));
                            next.water.push_back(w);
                        }
                    }
                }
                next.entries.push_back({pair.first,(head&0x800)!=0});
            }
            node=rd<uintptr_t>(node+4+size_t(n)*8);
        }
    }
    next.cell_start[cells]=uint32_t(next.entries.size());
    if(!memory.contains(owner+4,4)) return fail("collision owner unreadable");
    next.excluded_subarea=rd<uint32_t>(owner+4);
    if(const char *reason=nullptr; !scene_view_refresh(owner,l,next,&reason)) return fail(reason);
    out=std::move(next);return true;
}
namespace {
// The per-frame part of the refresh. Reads are guarded by a structured exception handler instead of asking the
// system about every memory region each frame (a VirtualQuery per region was a measurable share of the frame in
// Lower Jeuno). A region the game released faults here and the caller takes a fresh snapshot, as before.
enum class Reread { ok, owner_fault, grid_changed, subarea_changed, list_changed, object_fault };
Reread reread(uintptr_t owner,const SceneViewLayout &l,SceneViewGrid &grid) noexcept {
    __try {
        if(rd<uintptr_t>(owner+l.grid)!=grid.source) return Reread::grid_changed;
        if(rd<uint32_t>(owner+4)!=grid.excluded_subarea) return Reread::subarea_changed;
        grid.radius=rd<uint8_t>(owner+l.radius_mode)?2:1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return Reread::owner_fault; }
    // A zone without camera lists answers every query with "no list" (scene_view_query), so its collision objects are
    // never consulted: no need to re-read them every frame.
    if(grid.lists.empty()) return Reread::ok;
    __try {
        SceneViewObject *objects=grid.objects.data(); const size_t count=grid.objects.size();
        const SceneViewList *lists=grid.lists.data();
        for(size_t i=0;i<count;++i) {
            auto &c=objects[i];
            if(rd<uintptr_t>(c.source+l.object_list)!=(c.list?lists[c.list-1].source:0)) return Reread::list_changed;
            c.world=rd<XMFLOAT4X4>(c.source);c.inverse=rd<XMFLOAT4X4>(c.source+0x40);
            c.min_y=rd<float>(c.source+l.object_min_y);c.max_y=rd<float>(c.source+l.object_max_y);c.subarea=rd<uint32_t>(c.source+l.object_subarea);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { return Reread::object_fault; }
    return Reread::ok;
}
}
bool scene_view_refresh(uintptr_t owner,const SceneViewLayout &l,SceneViewGrid &grid,const char **reason) {
    const char *message=nullptr;
    switch(reread(owner,l,grid)) {
    case Reread::ok: return true;
    case Reread::owner_fault: message="collision owner unreadable"; break;
    case Reread::grid_changed: message="collision grid changed"; break;
    case Reread::subarea_changed: message="loaded subarea changed"; break;
    case Reread::list_changed: message="collision list changed"; break;
    case Reread::object_fault: message="collision object region changed"; break;
    }
    if(reason) *reason=message;
    return false;
}
SceneViewResult scene_view_query(const SceneViewGrid &grid,const XMFLOAT3 &eye) {
    if(grid.lists.empty()) return {};   // no camera lists: the only answer is "no list"
    auto result=segment(grid,{eye.x,eye.y-.51f,eye.z},eye.y+100.f);
    return result.hit ? result : segment(grid,{eye.x,eye.y+.51f,eye.z},eye.y-15.f);
}
bool scene_view_admits(const SceneViewGrid &grid,uint32_t list,uint32_t placement,bool own_distance,float distance_squared,float scale,float general_squared,const XMFLOAT3 &eye,const XMFLOAT3 &origin) {
    if (list) {
        if (list > grid.lists.size()) return false;
        const auto &members=grid.lists[list-1].members;
        if (placement >= members.size() || !members[placement]) return false;
    }
    const auto d=load(eye)-load(origin);
    return dot(d,d) <= (own_distance ? distance_squared*scale : general_squared);
}
}
