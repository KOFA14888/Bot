// All addresses/offsets below are for Standoff 2 1.2.0 (com.axlebolt.standoff2.huawei),
// APK SHA-256 af66433a38d81003d5b59523fada99678669032aa9cc9c8c3a7f2071a4e59ed5.
// RVAs are relative to the load base of libunity.so (IL2CPP combined library).
#pragma once
#include <cstdint>

namespace off {

// ---- libunity.so identity --------------------------------------------------
constexpr uint64_t kLibUnityExtent = 0xD6465B8ull;   // max(p_vaddr + p_memsz) over PT_LOAD
constexpr uint64_t kLibUnitySize   = 220995360ull;   // extracted file size

// ---- IL2CPP API (exported by libunity.so, see dump_out/api.h) ---------------
constexpr uint32_t kDomainGet              = 0x68E104C;
constexpr uint32_t kThreadAttach           = 0x68E1248;
constexpr uint32_t kClassFromName          = 0x68E0F14;
constexpr uint32_t kClassGetMethodFromName = 0x68E8164;
constexpr uint32_t kClassGetType           = 0x68E1024;
constexpr uint32_t kObjectNew              = 0x68E11F0;
constexpr uint32_t kObjectGetClass         = 0x68E11E8;
constexpr uint32_t kDomainAssemblyOpen     = 0x68E1050;
constexpr uint32_t kAssemblyGetImage       = 0x68E0EF0;
constexpr uint32_t kClassGetName           = 0x68E0FB0;
constexpr uint32_t kFree                   = 0x68E0EC8;
constexpr uint32_t kTypeGetObject          = 0x68E1254;   // il2cpp_type_get_object(const Il2CppType*) -> System.Type
// il2cpp_domain_get() lazily touches [[libunity+0xCC99D40]+0x150] and crashes with a null deref
// if called before il2cpp_init(); poll these two pointers before the first call.
constexpr uint32_t kIl2CppRuntimeSlot      = 0xCC99D40;
constexpr uint32_t kIl2CppRuntimeClass     = 0x150;

// ---- UnityEngine managed methods ------------------------------------------
constexpr uint32_t kCameraGetMain          = 0x7361AD0;   // static Camera Camera::get_main()
constexpr uint32_t kCameraWorldToScreen    = 0x73658AC;   // Vector3 Camera::WorldToScreenPoint(Vector3)
constexpr uint32_t kCameraPixelWidth       = 0x735E5F8;   // int Camera::get_pixelWidth()
constexpr uint32_t kCameraPixelHeight      = 0x735DB08;   // int Camera::get_pixelHeight()
constexpr uint32_t kTransformGetPosition   = 0x70B34F8;   // Vector3 Transform::get_position()
constexpr uint32_t kPhysicsRaycast         = 0x8EA5274;   // bool Physics::Raycast(Vector3, Vector3, float, int)
constexpr uint32_t kFindObjectsOfType      = 0x70A64B4;   // Object[] Object::FindObjectsOfType(Type, bool)

// ---- game / framework methods ---------------------------------------------
constexpr uint32_t kInjectEvent            = 0x5C1EC5C;   // UnityPlayer nativeInjectEvent(InputEvent, int)Z
constexpr uint32_t kLnxNdem                = 0xACD0C00;   // lnx::ndem()  (module tick; tail-calls xxsp)
constexpr uint32_t kLnxXxsp                = 0xACC8584;   // lnx::xxsp()  (applies dsj quats to transforms)
constexpr uint32_t kCxwWxad                = 0xA12BC54;   // Vector3 cxw::wxad()  (world position)
constexpr uint32_t kCxwKwts                = 0xA12FF08;   // Quaternion cxw::kwts() (world rotation)
constexpr uint32_t kXvbCjng                = 0x970DE5C;   // ReadOnlySpan<ibo> xvb::cjng() (all net objects)
constexpr uint32_t kContainerTryResolve    = 0x7099D30;   // bool VContainer.Container::TryResolve(Type, out object)
constexpr uint32_t kUnfZxxm                = 0xA058728;   // Task<bool> unf::zxxm(WeaponId, Nullable<byte>) (buy request)

// ---- native field offsets (dump_out/il2cpp-layouts.h + dump) --------------
namespace yul {                 // base class of every player module (ugi<T> : yul)
constexpr uint32_t kOwner = 0x18;   // ibo  (owning cxw)
constexpr uint32_t kWorld = 0x20;   // xao  (world interface)
constexpr uint32_t kFlag28 = 0x28;
constexpr uint32_t kFlag29 = 0x29;
}
namespace wjm {
constexpr uint32_t kNetId = 0x10;   // NetObjectId
constexpr uint32_t kWorld = 0x18;   // xao
constexpr uint32_t kKlb = 0x20;     // klb module list
constexpr uint32_t kMof = 0x28;     // mof component list
}
namespace klb {
constexpr uint32_t kJkf = 0x10;     // jkf[] modules
}
namespace cxw {
constexpr uint32_t kWorld = 0x18;   // xao (same slot as wjm.kWorld)
constexpr uint32_t kKlb = 0x20;
constexpr uint32_t kHp = 0x70;      // ydk
constexpr uint32_t kFvn = 0x78;     // fvn
constexpr uint32_t kBounds = 0x88;  // xdz
constexpr uint32_t kTeam = 0x90;    // byte team id
}
namespace ydk {
constexpr uint32_t kHp = 0x10;      // float
constexpr uint32_t kMaxHp = 0x14;   // float
constexpr uint32_t kArmor = 0x16;   // byte
constexpr uint32_t kFlag = 0x1C;
}
namespace xdz {
constexpr uint32_t kCenter = 0x18;  // Vector3
constexpr uint32_t kExtents = 0x24; // Vector3
}
namespace lnx {
constexpr uint32_t kDsj = 0x38;     // dsj*  (aim quaternions)
constexpr uint32_t kYdk = 0x40;
constexpr uint32_t kFvn = 0x48;
constexpr uint32_t kOvrt = 0x50;    // Transform* pitch pivot (camera)
constexpr uint32_t kUtde = 0x58;    // Transform* yaw pivot
}
namespace dsj {
constexpr uint32_t kYagk = 0x10;    // Quaternion full (pitch + yaw)
constexpr uint32_t kDxrv = 0x20;    // Quaternion yaw only
}
namespace scope {
constexpr uint32_t kContainer = 0x50;  // VContainer.Unity.LifetimeScope.<Container>
}
namespace hpcomp {
constexpr uint32_t kPlayerRef = 0x48;  // yzk<cxw> on PlayerControlsComponent (base of HpComponent)
}

}  // namespace off

// ---- NOT CONFIRMED on this build (deliberately no constants defined) ------------------
// These are the values a "full" bot would like to have. None of them has a measured RVA or field offset, so none is
// written here; a guessed number would be worse than an honest gap. What the shipped code does instead:
//   * account wallet / silver      -> econ.cpp reads a pointer chain the operator supplies in standoff.cfg
//                                     (econ_chain=libunity.so:<rva>:<+off,...>:<i32|i64>). Empty chain => the
//                                     Telegram summary prints "неизвестно" instead of a number.
//   * kill feed / match result     -> frags are a local estimate: enemy HP goes 1 -> 0 while we were firing.
//   * match objectives (bomb site, spawn points, buy zones) -> unused; the bot roams and hunts last seen enemies.
//   * weapon trigger / reload / movement input methods -> unused; the bot drives the real HUD with synthetic
//                                     MotionEvents through nativeInjectEvent (actuate.cpp), so no input function
//                                     has to be reversed. kInjectEvent above is already confirmed for this build.
//   * player velocity / run speed  -> unused; the stuck detector works from position deltas.
// HANDOFF.md contains the xref recipe that turns each of these into a confirmed number.

// IL2CPP object layout (dump_out/il2cpp-layouts.h)
namespace lay {
constexpr uint32_t kObjectKlass = 0x0;
constexpr uint32_t kClassNamespace = 0x48;
constexpr uint32_t kClassFields = 0x58;
constexpr uint32_t kClassName = 0x60;
constexpr uint32_t kClassStaticFields = 0x118;
constexpr uint32_t kArrayMaxLength = 0x18;
constexpr uint32_t kArrayElements = 0x20;
}
