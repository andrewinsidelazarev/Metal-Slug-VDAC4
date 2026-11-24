// SPDX-License-Identifier: MIT
#pragma once
#include "fix_objects.h"
namespace mslug {
struct ActorPoses {
    struct Column {
        uint16_t x,y,rows,reserved;
        const uint32_t* tiles()const{return reinterpret_cast<const uint32_t*>(this+1);}
        const Column* next()const{return reinterpret_cast<const Column*>(tiles()+rows);}
    };
    struct Pose {
        uint32_t bytes,first_tile;
        uint16_t columns,parts,bindings,phase_mask,x_phase,y_phase,phase,reserved;
        const Column* first()const{return reinterpret_cast<const Column*>(this+1);}
        const FixObjects::Part* images()const{
            return reinterpret_cast<const FixObjects::Part*>(reinterpret_cast<const uint8_t*>(this)+bytes)-parts;
        }
        const FixObjects::Binding* palettes()const{return reinterpret_cast<const FixObjects::Binding*>(images())-bindings;}
    };
    static_assert(sizeof(Pose)==24&&sizeof(Column)==8);
    static constexpr unsigned capacity=64;
    const Pose* poses[capacity]{};
    unsigned count=0;
    bool start(const uint8_t* data,unsigned size,unsigned banks){
        unsigned n=0;
        while(size){
            if(size<sizeof(Pose)||n==capacity)return false;
            const auto* p=reinterpret_cast<const Pose*>(data);
            if(!p->columns||p->columns>32||!p->parts||p->parts>32||!p->bindings||p->bindings>32||
               p->x_phase>=19||p->y_phase>=7||(p->phase_mask!=0&&p->phase_mask!=3&&p->phase_mask!=7)||
               p->phase>p->phase_mask||p->reserved||(p->bytes&3)||p->bytes>size||
               p->bytes<sizeof(Pose)+p->bindings*sizeof(FixObjects::Binding)+p->parts*sizeof(FixObjects::Part)||
               (n&&poses[n-1]->first_tile>p->first_tile))return false;
            unsigned used=sizeof(Pose);
            for(unsigned j=0;j<p->columns;++j){
                if(p->bytes-used<sizeof(Column))return false;
                const auto* c=reinterpret_cast<const Column*>(data+used);
                if(!c->rows||c->rows>32||c->reserved||c->x>=304||c->y>=224||
                   4*c->rows>p->bytes-used-sizeof(Column))return false;
                used+=sizeof(Column)+4*c->rows;
            }
            if(data+used!=reinterpret_cast<const uint8_t*>(p->palettes())||p->first_tile!=p->first()->tiles()[0])return false;
            for(unsigned j=0;j<p->bindings;++j)if(p->palettes()[j].slot>=256)return false;
            for(unsigned j=0;j<p->parts;++j)if(!FixObjects::valid_part(p->images()[j],banks))return false;
            poses[n++]=p;size-=p->bytes;data+=p->bytes;
        }
        count=n;return true;
    }
    const Pose* find(const ObjectScene& scene,unsigned begin,unsigned length,int x,int y)const{
        const uint32_t tile=scene.sprites[begin].tiles[0];
        unsigned lo=0,hi=count;
        while(lo<hi){const unsigned m=(lo+hi)/2;if(poses[m]->first_tile<tile)lo=m+1;else hi=m;}
        for(;lo<count&&poses[lo]->first_tile==tile;++lo){
            const auto& p=*poses[lo];
            if(p.columns!=length||p.x_phase!=unsigned(x)%19||p.y_phase!=unsigned(y)%7||
               (scene.animation&p.phase_mask)!=p.phase)continue;
            const auto* c=p.first();
            unsigned j=0;
            for(;j<length;++j,c=c->next()){
                const auto& s=scene.sprites[begin+j];
                if(s.x!=x+c->x||s.y!=y+c->y||s.rows!=c->rows||std::memcmp(c->tiles(),s.tiles,4*c->rows))break;
            }
            if(j!=length)continue;
            for(j=0;j<p.bindings;++j){
                const auto& b=p.palettes()[j];
                if(std::memcmp(b.colors,scene.colors+16*b.slot+1,sizeof b.colors))break;
            }
            if(j==p.bindings)return &p;
        }
        return nullptr;
    }
};
}
