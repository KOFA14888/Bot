#include "il2cpp.h"

#include <cstring>

#include "log.h"
#include "mem.h"
#include "offsets.h"

namespace il2 {

Api g;

static bool runtime_ready(uintptr_t b) {
    uint64_t p = 0, q = 0;
    if (!safe_read_u64(b + off::cur().kIl2CppRuntimeSlot, p) || !p) return false;
    if (!safe_read_u64(p + off::cur().kIl2CppRuntimeClass, q) || !q) return false;
    return true;
}

bool Api::init(uintptr_t libunity_base) {
    if (ready) return true;
    base = libunity_base;
    if (!base) return false;
    if (!runtime_ready(base)) {
        static int waited = 0;
        if (++waited % 10 == 1) {
            uint64_t p = 0, q = 0;
            safe_read_u64(base + off::cur().kIl2CppRuntimeSlot, p);
            if (p) safe_read_u64(p + off::cur().kIl2CppRuntimeClass, q);
            LOGI("il2cpp not ready yet (slot=%p class=%p, %d)", reinterpret_cast<void*>(p), reinterpret_cast<void*>(q), waited);
        }
        return false;
    }
    domain_get = reinterpret_cast<decltype(domain_get)>(base + off::cur().kDomainGet);
    thread_attach = reinterpret_cast<decltype(thread_attach)>(base + off::cur().kThreadAttach);
    class_from_name = reinterpret_cast<decltype(class_from_name)>(base + off::cur().kClassFromName);
    class_get_method_from_name = reinterpret_cast<decltype(class_get_method_from_name)>(base + off::cur().kClassGetMethodFromName);
    class_get_type = reinterpret_cast<decltype(class_get_type)>(base + off::cur().kClassGetType);
    type_get_object = reinterpret_cast<decltype(type_get_object)>(base + off::cur().kTypeGetObject);
    domain_assembly_open = reinterpret_cast<decltype(domain_assembly_open)>(base + off::cur().kDomainAssemblyOpen);
    assembly_get_image = reinterpret_cast<decltype(assembly_get_image)>(base + off::cur().kAssemblyGetImage);
    object_get_class = reinterpret_cast<decltype(object_get_class)>(base + off::cur().kObjectGetClass);
    class_get_name = reinterpret_cast<decltype(class_get_name)>(base + off::cur().kClassGetName);
    domain = domain_get ? domain_get() : nullptr;
    if (!domain || !class_from_name) {
        LOGE("il2cpp init failed (domain=%p)", domain);
        return false;
    }
    if (thread_attach) thread_attach(domain);
    ready = true;
    LOGI("il2cpp api ready, domain=%p", domain);
    return true;
}

void* Api::image(const char* assembly_name) {
    if (!ready || !assembly_name) return nullptr;
    for (int i = 0; i < image_cache_n; ++i)
        if (image_cache_key[i] == assembly_name) return image_cache_val[i];
    void* as = domain_assembly_open(domain, assembly_name);
    if (!as) {
        LOGW("domain_assembly_open(%s) failed", assembly_name);
        return nullptr;
    }
    void* img = assembly_get_image(as);
    if (!img) {
        LOGW("assembly_get_image(%s) failed", assembly_name);
        return nullptr;
    }
    if (image_cache_n < 16) {
        image_cache_key[image_cache_n] = const_cast<char*>(assembly_name);
        image_cache_val[image_cache_n] = img;
        ++image_cache_n;
    }
    return img;
}

void* Api::klass(const char* assembly_name, const char* ns, const char* name) {
    void* img = image(assembly_name);
    if (!img) return nullptr;
    void* k = class_from_name(img, ns ? ns : "", name);
    if (!k) LOGW("class_from_name(%s, %s, %s) failed", assembly_name, ns ? ns : "", name);
    return k;
}

void* Api::type_of(void* klass) {
    if (!klass || !class_get_type) return nullptr;
    return class_get_type(klass);
}

void* Api::type_object_of(void* klass) {
    void* t = type_of(klass);
    if (!t || !type_get_object) return nullptr;
    return type_get_object(t);
}

const char* klass_name_safe(void* klass) {
    if (!klass) return nullptr;
    uint64_t namep = 0;
    if (!safe_read_u64(reinterpret_cast<uintptr_t>(klass) + lay::kClassName, namep)) return nullptr;
    static thread_local char buf[80];
    if (!safe_read_cstr(namep, buf, sizeof buf)) return nullptr;
    return buf;
}

bool klass_is(void* klass, const char* name) {
    const char* n = klass_name_safe(klass);
    return n && std::strcmp(n, name) == 0;
}

}  // namespace il2
