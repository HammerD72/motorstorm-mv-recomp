#pragma once
#include <cstdint>
#if PORT_WARP_POSE_TRACE
struct ppu_context;
namespace motorstorm::warp {
enum Site : unsigned { PhysicsStep=1,VisualUpdate=2,ChassisCopy=3,TransformRead=4,HierarchyWrite=5 };
class Scope {
    bool observed_=false;
    unsigned site_=0;
    std::uint32_t object_=0,related_=0,output_=0,node_=0;
    std::uint64_t span_=0,thread_=0,lr_=0,argument_=0;
    void record(unsigned phase) const noexcept;
public:
    Scope(const ppu_context*,unsigned) noexcept;
    ~Scope();
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
};
}
bool motorstorm_warp_pose_init(const char* elf);
void motorstorm_warp_pose_present(std::uint32_t guest_flip) noexcept;
#else
#include <cstdlib>
#include <cstring>
inline bool motorstorm_warp_pose_init(const char*) {
    const char* v=std::getenv("MS_WARP_POSE_TRACE");
    return !v || !std::strcmp(v,"0");
}
inline void motorstorm_warp_pose_present(std::uint32_t) noexcept {}
#endif
