#pragma once










#include <cstdint>

namespace aurion::emu_api
{

inline constexpr uint32_t VERSION = 1;
inline constexpr const char* ATTACH_EXPORT = "Aurion_emu_attach";


enum class Effect : int32_t
{
    Live = 0,
    NextAttach = 1,
};


enum FlagResult : int32_t
{
    FLAG_LIVE = 1,
    FLAG_NEXT_ATTACH = 0,
    FLAG_UNKNOWN = -1,
    FLAG_REJECTED = -2,
};

struct FlagInfo
{
    const char* name;
    uint32_t mask;
    Effect effect;
    const char* note;
};

struct Api
{
    uint32_t version;
    uint32_t flag_count;
    const FlagInfo* flags;


    int (*flag_get)(const char* name);

    int (*flag_set)(const char* name, int value);

    uint32_t (*seed)(void);

    int (*seed_set)(const char* profile);



    int (*console)(int open);



    int (*status)(char* out, uint32_t cap);

    const char* build;
    const char* (*module_status)(void);
};

using AttachFn = void (*)(const Api*);

}
