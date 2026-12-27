#pragma once
#include <cstdint>

namespace il2 {

struct Api {
    uintptr_t base = 0;
    bool ready = false;

    void* (*domain_get)();
    void* (*thread_attach)(void* domain);
    void* (*class_from_name)(void* image, const char* ns, const char* name);
    void* (*class_get_method_from_name)(void* klass, const char* name, int argc);
    void* (*class_get_type)(void* klass);
    void* (*type_get_object)(void* il2cpp_type);
    void* (*domain_assembly_open)(void* domain, const char* name);
    void* (*assembly_get_image)(void* assembly);

    void* (*object_get_class)(void* obj);
    const char* (*class_get_name)(void* klass);

    void* domain = nullptr;
    void* image_cache_key[16] = {};
    void* image_cache_val[16] = {};
    int image_cache_n = 0;

    bool init(uintptr_t libunity_base);
    void* image(const char* assembly_name);
    void* klass(const char* assembly_name, const char* ns, const char* name);
    void* type_of(void* klass);
    void* type_object_of(void* klass);  // System.Type object (Il2CppReflectionType*) for passing to managed methods
};

extern Api g;

inline void* obj_klass(void* obj) { return obj ? *reinterpret_cast<void**>(obj) : nullptr; }
const char* klass_name_safe(void* klass);
bool klass_is(void* klass, const char* name);

}  // namespace il2
