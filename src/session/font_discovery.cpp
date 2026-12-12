module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>
#include <dwrite.h>
#elif defined(__APPLE__)
#include <dlfcn.h>
#else
#include <dlfcn.h>
#endif

module paniterm.settings;

import std;

namespace paniterm::session {

namespace {

constexpr std::array<std::string_view, 32> kNerdFontPriority = {
    "JetBrainsMono Nerd Font Mono",
    "JetBrainsMono Nerd Font",
    "JetBrainsMono NFM",
    "JetBrainsMono NF",
    "CaskaydiaCove Nerd Font Mono",
    "CaskaydiaCove Nerd Font",
    "CaskaydiaCove NFM",
    "CaskaydiaCove NF",
    "CaskaydiaMono Nerd Font Mono",
    "CaskaydiaMono Nerd Font",
    "CaskaydiaMono NFM",
    "CaskaydiaMono NF",
    "Cascadia Code NF",
    "Cascadia Mono NF",
    "Cascadia Code PL",
    "Cascadia Mono PL",
    "MesloLGS NF",
    "MesloLGS Nerd Font Mono",
    "MesloLGS Nerd Font",
    "FiraCode Nerd Font Mono",
    "FiraCode Nerd Font",
    "FiraCode NFM",
    "FiraCode NF",
    "Hack Nerd Font Mono",
    "Hack Nerd Font",
    "Maple Mono NF CN",
    "Maple Mono NF",
    "Sarasa Term SC Nerd",
    "Sarasa Mono SC Nerd",
    "0xProto Nerd Font Mono",
    "0xProto Nerd Font",
    "DejaVu Sans Mono",
};

constexpr std::array<std::string_view, 18> kUiFontPriority = {
    "Microsoft YaHei UI",
    "Segoe UI Variable",
    "Segoe UI",
    "PingFang SC",
    "Noto Sans CJK SC",
    "Source Han Sans SC",
    "HarmonyOS Sans SC",
    "MiSans",
    "vivo Sans",
    "Inter",
    "Adwaita Sans",
    "Noto Sans",
    "Maple Mono NF CN",
    "Sarasa Gothic SC",
    "WenQuanYi Micro Hei",
    "DejaVu Sans",
    "Liberation Sans",
    "Ubuntu",
};

std::size_t UiPriorityRank(std::string_view family) noexcept {
    for (std::size_t i = 0; i < kUiFontPriority.size(); ++i) {
        if (kUiFontPriority[i] == family) return i;
    }
    return kUiFontPriority.size();
}

void SortUiFontNames(std::vector<std::string>& fonts) {
    std::sort(fonts.begin(), fonts.end(), [](const std::string& a, const std::string& b) {
        const std::size_t ra = UiPriorityRank(a);
        const std::size_t rb = UiPriorityRank(b);
        if (ra != rb) return ra < rb;
        return a < b;
    });
    fonts.erase(std::unique(fonts.begin(), fonts.end()), fonts.end());
}

std::string TrimAsciiCopy(std::string_view text) {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' ||
            text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' ||
            text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

std::size_t PriorityRank(std::string_view family) noexcept {
    for (std::size_t i = 0; i < kNerdFontPriority.size(); ++i) {
        if (kNerdFontPriority[i] == family) return i;
    }
    return kNerdFontPriority.size();
}

void SortFontChoices(std::vector<TerminalFontChoice>& fonts) {
    std::sort(fonts.begin(), fonts.end(), [](const TerminalFontChoice& a, const TerminalFontChoice& b) {
        if (a.has_powerline_glyphs != b.has_powerline_glyphs) {
            return a.has_powerline_glyphs > b.has_powerline_glyphs;
        }
        const std::size_t ra = PriorityRank(a.family);
        const std::size_t rb = PriorityRank(b.family);
        if (ra != rb) return ra < rb;
        return a.family < b.family;
    });
}

#ifdef _WIN32

template <typename T>
class ComRef {
public:
    ComRef() = default;
    ComRef(const ComRef&) = delete;
    ComRef& operator=(const ComRef&) = delete;
    ComRef(ComRef&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
    ComRef& operator=(ComRef&& other) noexcept {
        if (this != &other) {
            Reset();
            ptr_ = std::exchange(other.ptr_, nullptr);
        }
        return *this;
    }
    ~ComRef() { Reset(); }

    T* Get() const noexcept { return ptr_; }
    T** Out() noexcept {
        Reset();
        return &ptr_;
    }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    void Reset() noexcept {
        if (ptr_ != nullptr) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_ = nullptr;
};

std::string WideToUtf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(
            CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), bytes, nullptr, nullptr) <= 0) {
        return {};
    }
    return out;
}

std::string ReadFamilyNameUtf8(IDWriteFontFamily* family) {
    ComRef<IDWriteLocalizedStrings> names;
    if (FAILED(family->GetFamilyNames(names.Out())) || !names) return {};
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(names->FindLocaleName(L"en-us", &index, &exists)) || !exists) {
        index = 0;
    }
    UINT32 len = 0;
    if (FAILED(names->GetStringLength(index, &len)) || len == 0) return {};
    std::wstring wide(static_cast<std::size_t>(len) + 1U, L'\0');
    if (FAILED(names->GetString(index, wide.data(), len + 1U))) return {};
    wide.resize(len);
    return WideToUtf8(wide);
}

bool IsDirectWriteMonospace(IDWriteFont* font) {
    ComRef<IDWriteFontFace> face;
    if (FAILED(font->CreateFontFace(face.Out())) || !face) return false;
    const UINT32 codepoints[2] = {'i', 'M'};
    UINT16 indices[2]{};
    if (FAILED(face->GetGlyphIndices(codepoints, 2, indices))) return false;
    if (indices[0] == 0 || indices[1] == 0) return false;
    DWRITE_GLYPH_METRICS metrics[2]{};
    if (FAILED(face->GetDesignGlyphMetrics(indices, 2, metrics, FALSE))) return false;
    return metrics[0].advanceWidth > 0 && metrics[0].advanceWidth == metrics[1].advanceWidth;
}

bool HasPowerlineGlyphsDirectWrite(IDWriteFont* font) {
    BOOL has_arrow = FALSE;
    BOOL has_round = FALSE;
    if (FAILED(font->HasCharacter(0xE0B0U, &has_arrow)) || !has_arrow) return false;
    if (FAILED(font->HasCharacter(0xE0B6U, &has_round)) || !has_round) return false;
    return true;
}

std::vector<TerminalFontChoice> EnumerateWindowsFonts() {
    std::vector<TerminalFontChoice> out;
    const HMODULE dwrite_mod = LoadLibraryW(L"dwrite.dll");
    if (dwrite_mod == nullptr) return out;
    struct LibCloser {
        HMODULE mod;
        ~LibCloser() {
            if (mod != nullptr) FreeLibrary(mod);
        }
    } closer{dwrite_mod};

    using CreateFactoryFn = HRESULT (WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
    const auto create_factory = reinterpret_cast<CreateFactoryFn>(
        GetProcAddress(dwrite_mod, "DWriteCreateFactory"));
    if (create_factory == nullptr) return out;

    ComRef<IDWriteFactory> factory;
    if (FAILED(create_factory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(factory.Out()))) ||
        !factory) {
        return out;
    }

    ComRef<IDWriteFontCollection> collection;
    if (FAILED(factory->GetSystemFontCollection(collection.Out(), FALSE)) || !collection) {
        return out;
    }

    const UINT32 count = collection->GetFontFamilyCount();
    for (UINT32 i = 0; i < count; ++i) {
        ComRef<IDWriteFontFamily> family;
        if (FAILED(collection->GetFontFamily(i, family.Out())) || !family) continue;

        const std::string name = ReadFamilyNameUtf8(family.Get());
        if (name.empty() || name.front() == '@') continue;

        ComRef<IDWriteFont> regular;
        if (FAILED(family->GetFirstMatchingFont(
                DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,
                DWRITE_FONT_STYLE_NORMAL,
                regular.Out())) ||
            !regular) {
            continue;
        }
        if (!IsDirectWriteMonospace(regular.Get())) continue;

        out.push_back(TerminalFontChoice{
            .family = name,
            .has_powerline_glyphs = HasPowerlineGlyphsDirectWrite(regular.Get()),
        });
    }

    SortFontChoices(out);
    return out;
}

std::vector<std::string> EnumerateWindowsUiFonts() {
    std::vector<std::string> out;
    const HMODULE dwrite_mod = LoadLibraryW(L"dwrite.dll");
    if (dwrite_mod == nullptr) return out;
    struct LibCloser {
        HMODULE mod;
        ~LibCloser() {
            if (mod != nullptr) FreeLibrary(mod);
        }
    } closer{dwrite_mod};

    using CreateFactoryFn = HRESULT (WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
    const auto create_factory = reinterpret_cast<CreateFactoryFn>(
        GetProcAddress(dwrite_mod, "DWriteCreateFactory"));
    if (create_factory == nullptr) return out;

    ComRef<IDWriteFactory> factory;
    if (FAILED(create_factory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(factory.Out()))) ||
        !factory) {
        return out;
    }

    ComRef<IDWriteFontCollection> collection;
    if (FAILED(factory->GetSystemFontCollection(collection.Out(), FALSE)) || !collection) {
        return out;
    }

    const UINT32 count = collection->GetFontFamilyCount();
    for (UINT32 i = 0; i < count; ++i) {
        ComRef<IDWriteFontFamily> family;
        if (FAILED(collection->GetFontFamily(i, family.Out())) || !family) continue;
        const std::string name = ReadFamilyNameUtf8(family.Get());
        if (name.empty() || name.front() == '@') continue;
        out.push_back(name);
    }
    SortUiFontNames(out);
    return out;
}

#elif defined(__APPLE__)

std::vector<TerminalFontChoice> EnumerateMacFonts() {
    std::vector<TerminalFontChoice> out;
    void* ct = dlopen("/System/Library/Frameworks/CoreText.framework/CoreText", RTLD_LAZY);
    void* cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
    if (ct == nullptr || cf == nullptr) {
        if (ct != nullptr) dlclose(ct);
        if (cf != nullptr) dlclose(cf);
        return out;
    }
    struct HandleCloser {
        void* ct_mod;
        void* cf_mod;
        ~HandleCloser() {
            if (ct_mod != nullptr) dlclose(ct_mod);
            if (cf_mod != nullptr) dlclose(cf_mod);
        }
    } closer{ct, cf};

    using CopyFamiliesFn = const void* (*)();
    using CreateFontFn = const void* (*)(const void* name, double size, const void* matrix);
    using GetTraitsFn = std::uint32_t (*)(const void* font);
    using GetGlyphsFn = bool (*)(const void* font, const std::uint16_t* chars, std::uint16_t* glyphs, long count);
    using ArrayCountFn = long (*)(const void* arr);
    using ArrayValueFn = const void* (*)(const void* arr, long idx);
    using GetCStringFn = bool (*)(const void* str, char* buf, long buf_size, std::uint32_t encoding);
    using ReleaseFn = void (*)(const void* obj);

    const auto copy_families = reinterpret_cast<CopyFamiliesFn>(dlsym(ct, "CTFontManagerCopyAvailableFontFamilyNames"));
    const auto create_font = reinterpret_cast<CreateFontFn>(dlsym(ct, "CTFontCreateWithName"));
    const auto get_traits = reinterpret_cast<GetTraitsFn>(dlsym(ct, "CTFontGetSymbolicTraits"));
    const auto get_glyphs = reinterpret_cast<GetGlyphsFn>(dlsym(ct, "CTFontGetGlyphsForCharacters"));
    const auto array_count = reinterpret_cast<ArrayCountFn>(dlsym(cf, "CFArrayGetCount"));
    const auto array_value = reinterpret_cast<ArrayValueFn>(dlsym(cf, "CFArrayGetValueAtIndex"));
    const auto get_cstr = reinterpret_cast<GetCStringFn>(dlsym(cf, "CFStringGetCString"));
    const auto cf_release = reinterpret_cast<ReleaseFn>(dlsym(cf, "CFRelease"));
    if (!copy_families || !create_font || !get_traits || !get_glyphs ||
        !array_count || !array_value || !get_cstr || !cf_release) {
        return out;
    }

    constexpr std::uint32_t kUtf8Encoding = 0x08000100U;
    constexpr std::uint32_t kMonoTrait = (1U << 10);

    const void* arr = copy_families();
    if (arr == nullptr) return out;

    const long n = array_count(arr);
    for (long i = 0; i < n; ++i) {
        const void* cf_name = array_value(arr, i);
        if (cf_name == nullptr) continue;
        char buf[256]{};
        if (!get_cstr(cf_name, buf, sizeof(buf), kUtf8Encoding) || buf[0] == '\0' || buf[0] == '.') {
            continue;
        }
        const void* font = create_font(cf_name, 14.0, nullptr);
        if (font == nullptr) continue;
        const std::uint32_t traits = get_traits(font);
        if ((traits & kMonoTrait) != 0U) {
            const std::uint16_t chars[2] = {0xE0B0U, 0xE0B6U};
            std::uint16_t glyphs[2]{};
            const bool has_pl = get_glyphs(font, chars, glyphs, 2) && glyphs[0] != 0 && glyphs[1] != 0;
            out.push_back(TerminalFontChoice{
                .family = buf,
                .has_powerline_glyphs = has_pl,
            });
        }
        cf_release(font);
    }
    cf_release(arr);

    SortFontChoices(out);
    return out;
}

std::vector<std::string> EnumerateMacUiFonts() {
    std::vector<std::string> out;
    void* ct = dlopen("/System/Library/Frameworks/CoreText.framework/CoreText", RTLD_LAZY);
    void* cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
    if (ct == nullptr || cf == nullptr) {
        if (ct != nullptr) dlclose(ct);
        if (cf != nullptr) dlclose(cf);
        return out;
    }
    struct HandleCloser {
        void* ct_mod;
        void* cf_mod;
        ~HandleCloser() {
            if (ct_mod != nullptr) dlclose(ct_mod);
            if (cf_mod != nullptr) dlclose(cf_mod);
        }
    } closer{ct, cf};

    using CopyFamiliesFn = const void* (*)();
    using ArrayCountFn = long (*)(const void* arr);
    using ArrayValueFn = const void* (*)(const void* arr, long idx);
    using GetCStringFn = bool (*)(const void* str, char* buf, long buf_size, std::uint32_t encoding);
    using ReleaseFn = void (*)(const void* obj);

    const auto copy_families = reinterpret_cast<CopyFamiliesFn>(dlsym(ct, "CTFontManagerCopyAvailableFontFamilyNames"));
    const auto array_count = reinterpret_cast<ArrayCountFn>(dlsym(cf, "CFArrayGetCount"));
    const auto array_value = reinterpret_cast<ArrayValueFn>(dlsym(cf, "CFArrayGetValueAtIndex"));
    const auto get_cstr = reinterpret_cast<GetCStringFn>(dlsym(cf, "CFStringGetCString"));
    const auto cf_release = reinterpret_cast<ReleaseFn>(dlsym(cf, "CFRelease"));
    if (!copy_families || !array_count || !array_value || !get_cstr || !cf_release) {
        return out;
    }

    constexpr std::uint32_t kUtf8Encoding = 0x08000100U;
    const void* arr = copy_families();
    if (arr == nullptr) return out;
    const long n = array_count(arr);
    for (long i = 0; i < n; ++i) {
        const void* cf_name = array_value(arr, i);
        if (cf_name == nullptr) continue;
        char buf[256]{};
        if (!get_cstr(cf_name, buf, sizeof(buf), kUtf8Encoding) || buf[0] == '\0' || buf[0] == '.') {
            continue;
        }
        out.emplace_back(buf);
    }
    cf_release(arr);
    SortUiFontNames(out);
    return out;
}

#else

struct FcFontSetRaw {
    int nfont;
    int sfont;
    void** fonts;
};

struct FcApi {
    void* lib = nullptr;
    void* (*init_load_config_and_fonts)() = nullptr;
    void (*config_destroy)(void*) = nullptr;
    void* (*pattern_create)() = nullptr;
    void* (*name_parse)(const unsigned char*) = nullptr;
    int (*config_substitute)(void*, void*, int) = nullptr;
    void (*default_substitute)(void*) = nullptr;
    void* (*font_match)(void*, void*, int*) = nullptr;
    void* (*object_set_create)() = nullptr;
    int (*object_set_add)(void*, const char*) = nullptr;
    void (*object_set_destroy)(void*) = nullptr;
    FcFontSetRaw* (*font_list)(void*, void*, void*) = nullptr;
    void (*font_set_destroy)(FcFontSetRaw*) = nullptr;
    void (*pattern_destroy)(void*) = nullptr;
    int (*pattern_get_string)(const void*, const char*, int, unsigned char**) = nullptr;
    int (*pattern_get_integer)(const void*, const char*, int, int*) = nullptr;
    int (*pattern_get_charset)(const void*, const char*, int, void**) = nullptr;
    int (*charset_has_char)(const void*, std::uint32_t) = nullptr;

    bool Load() {
        lib = dlopen("libfontconfig.so.1", RTLD_LAZY);
        if (lib == nullptr) lib = dlopen("libfontconfig.so", RTLD_LAZY);
        if (lib == nullptr) return false;
        init_load_config_and_fonts = reinterpret_cast<void* (*)()>(dlsym(lib, "FcInitLoadConfigAndFonts"));
        config_destroy = reinterpret_cast<void (*)(void*)>(dlsym(lib, "FcConfigDestroy"));
        pattern_create = reinterpret_cast<void* (*)()>(dlsym(lib, "FcPatternCreate"));
        name_parse = reinterpret_cast<void* (*)(const unsigned char*)>(dlsym(lib, "FcNameParse"));
        config_substitute = reinterpret_cast<int (*)(void*, void*, int)>(dlsym(lib, "FcConfigSubstitute"));
        default_substitute = reinterpret_cast<void (*)(void*)>(dlsym(lib, "FcDefaultSubstitute"));
        font_match = reinterpret_cast<void* (*)(void*, void*, int*)>(dlsym(lib, "FcFontMatch"));
        object_set_create = reinterpret_cast<void* (*)()>(dlsym(lib, "FcObjectSetCreate"));
        object_set_add = reinterpret_cast<int (*)(void*, const char*)>(dlsym(lib, "FcObjectSetAdd"));
        object_set_destroy = reinterpret_cast<void (*)(void*)>(dlsym(lib, "FcObjectSetDestroy"));
        font_list = reinterpret_cast<FcFontSetRaw* (*)(void*, void*, void*)>(dlsym(lib, "FcFontList"));
        font_set_destroy = reinterpret_cast<void (*)(FcFontSetRaw*)>(dlsym(lib, "FcFontSetDestroy"));
        pattern_destroy = reinterpret_cast<void (*)(void*)>(dlsym(lib, "FcPatternDestroy"));
        pattern_get_string = reinterpret_cast<int (*)(const void*, const char*, int, unsigned char**)>(
            dlsym(lib, "FcPatternGetString"));
        pattern_get_integer = reinterpret_cast<int (*)(const void*, const char*, int, int*)>(
            dlsym(lib, "FcPatternGetInteger"));
        pattern_get_charset = reinterpret_cast<int (*)(const void*, const char*, int, void**)>(
            dlsym(lib, "FcPatternGetCharSet"));
        charset_has_char = reinterpret_cast<int (*)(const void*, std::uint32_t)>(dlsym(lib, "FcCharSetHasChar"));
        return init_load_config_and_fonts && config_destroy && pattern_create && name_parse &&
               config_substitute && default_substitute && font_match && object_set_create &&
               object_set_add && object_set_destroy && font_list && font_set_destroy &&
               pattern_destroy && pattern_get_string && pattern_get_integer &&
               pattern_get_charset && charset_has_char;
    }

    ~FcApi() {
        if (lib != nullptr) dlclose(lib);
    }
};

// 通过 Fontconfig 解析通用族名对应的首个真实已安装字体名，避免向 Pango 传递未解析的通用回退别名
std::string MatchSingleLinuxFontFamily(const char* pattern_text) {
    FcApi fc;
    if (!fc.Load()) return {};
    void* cfg = fc.init_load_config_and_fonts();
    if (cfg == nullptr) return {};
    void* pat = fc.name_parse(reinterpret_cast<const unsigned char*>(pattern_text));
    if (pat == nullptr) {
        fc.config_destroy(cfg);
        return {};
    }
    fc.config_substitute(cfg, pat, 0);
    fc.default_substitute(pat);
    int result = 1;
    void* matched = fc.font_match(cfg, pat, &result);
    std::string family;
    if (matched != nullptr && result == 0) {
        unsigned char* raw = nullptr;
        if (fc.pattern_get_string(matched, "family", 0, &raw) == 0 && raw != nullptr && raw[0] != '\0') {
            family = reinterpret_cast<const char*>(raw);
        }
    }
    if (matched != nullptr) fc.pattern_destroy(matched);
    fc.pattern_destroy(pat);
    fc.config_destroy(cfg);
    return family;
}

std::vector<TerminalFontChoice> DefaultLinuxFontCatalog() {
    return {
        {"JetBrainsMono Nerd Font Mono", true},
        {"CaskaydiaCove Nerd Font Mono", true},
        {"FiraCode Nerd Font Mono", true},
        {"Hack Nerd Font Mono", true},
        {"MesloLGS NF", true},
        {"Maple Mono NF CN", true},
        {"JetBrains Mono", false},
        {"Adwaita Mono", false},
        {"DejaVu Sans Mono", false},
    };
}

// 通过动态加载 libfontconfig.so.1 实时枚举 Linux 本机已安装的等宽与双宽（含中英等宽）字体
std::vector<TerminalFontChoice> EnumerateLinuxFonts() {
    FcApi fc;
    if (!fc.Load()) return DefaultLinuxFontCatalog();
    void* cfg = fc.init_load_config_and_fonts();
    if (cfg == nullptr) return DefaultLinuxFontCatalog();
    void* pat = fc.pattern_create();
    void* os = fc.object_set_create();
    if (pat == nullptr || os == nullptr) {
        if (pat != nullptr) fc.pattern_destroy(pat);
        if (os != nullptr) fc.object_set_destroy(os);
        fc.config_destroy(cfg);
        return DefaultLinuxFontCatalog();
    }
    fc.object_set_add(os, "family");
    fc.object_set_add(os, "spacing");
    fc.object_set_add(os, "charset");

    FcFontSetRaw* fs = fc.font_list(cfg, pat, os);
    std::unordered_map<std::string, bool> by_family;
    if (fs != nullptr && fs->fonts != nullptr) {
        for (int i = 0; i < fs->nfont; ++i) {
            void* entry = fs->fonts[i];
            if (entry == nullptr) continue;
            unsigned char* raw_fam = nullptr;
            if (fc.pattern_get_string(entry, "family", 0, &raw_fam) != 0 || raw_fam == nullptr || raw_fam[0] == '\0') {
                continue;
            }
            const std::string fam(reinterpret_cast<const char*>(raw_fam));
            int spacing = 0;
            const bool has_spacing = fc.pattern_get_integer(entry, "spacing", 0, &spacing) == 0;
            // FC_DUAL (90) 涵盖中英 2:1 等宽字体（如 Maple Mono NF CN），FC_MONO (100) 与 FC_CHARCELL (110) 为纯等宽
            const bool is_mono = (has_spacing && spacing >= 90) || PriorityRank(fam) < kNerdFontPriority.size();
            if (!is_mono) continue;

            bool has_pl = false;
            void* cs = nullptr;
            if (fc.pattern_get_charset(entry, "charset", 0, &cs) == 0 && cs != nullptr) {
                has_pl = fc.charset_has_char(cs, 0xE0B0U) != 0 && fc.charset_has_char(cs, 0xE0B6U) != 0;
            }
            auto it = by_family.find(fam);
            if (it == by_family.end()) {
                by_family.emplace(fam, has_pl);
            } else {
                it->second = it->second || has_pl;
            }
        }
        fc.font_set_destroy(fs);
    }
    fc.object_set_destroy(os);
    fc.pattern_destroy(pat);
    fc.config_destroy(cfg);

    if (by_family.empty()) return DefaultLinuxFontCatalog();
    std::vector<TerminalFontChoice> out;
    out.reserve(by_family.size());
    for (auto& [fam, has_pl] : by_family) {
        out.push_back(TerminalFontChoice{.family = fam, .has_powerline_glyphs = has_pl});
    }
    SortFontChoices(out);
    return out;
}

// 枚举本机已安装界面字体：优先列出常见界面字体与支持简体中文的字体，避免下拉菜单充斥符号/专有字体
std::vector<std::string> EnumerateLinuxUiFonts() {
    FcApi fc;
    if (!fc.Load()) return {};
    void* cfg = fc.init_load_config_and_fonts();
    if (cfg == nullptr) return {};
    void* pat = fc.pattern_create();
    void* os = fc.object_set_create();
    if (pat == nullptr || os == nullptr) {
        if (pat != nullptr) fc.pattern_destroy(pat);
        if (os != nullptr) fc.object_set_destroy(os);
        fc.config_destroy(cfg);
        return {};
    }
    fc.object_set_add(os, "family");
    fc.object_set_add(os, "charset");

    FcFontSetRaw* fs = fc.font_list(cfg, pat, os);
    std::unordered_set<std::string> kept;
    if (fs != nullptr && fs->fonts != nullptr) {
        for (int i = 0; i < fs->nfont; ++i) {
            void* entry = fs->fonts[i];
            if (entry == nullptr) continue;
            unsigned char* raw_fam = nullptr;
            if (fc.pattern_get_string(entry, "family", 0, &raw_fam) != 0 || raw_fam == nullptr || raw_fam[0] == '\0') {
                continue;
            }
            const std::string fam(reinterpret_cast<const char*>(raw_fam));
            if (UiPriorityRank(fam) < kUiFontPriority.size()) {
                kept.insert(fam);
                continue;
            }
            void* cs = nullptr;
            if (fc.pattern_get_charset(entry, "charset", 0, &cs) == 0 && cs != nullptr) {
                const bool has_latin = fc.charset_has_char(cs, static_cast<std::uint32_t>('A')) != 0;
                const bool has_cjk = fc.charset_has_char(cs, 0x4E2DU) != 0;
                if (has_latin && has_cjk) {
                    kept.insert(fam);
                }
            }
        }
        fc.font_set_destroy(fs);
    }
    fc.object_set_destroy(os);
    fc.pattern_destroy(pat);
    fc.config_destroy(cfg);

    std::vector<std::string> out(kept.begin(), kept.end());
    SortUiFontNames(out);
    return out;
}

#endif

std::string PickBestAutoFontFamily() {
#if defined(_WIN32)
    const auto fonts = EnumerateWindowsFonts();
    for (const auto& choice : fonts) {
        if (choice.has_powerline_glyphs) return choice.family;
    }
    if (!fonts.empty()) return fonts.front().family;
    return {};
#elif defined(__APPLE__)
    const auto fonts = EnumerateMacFonts();
    for (const auto& choice : fonts) {
        if (choice.has_powerline_glyphs) return choice.family;
    }
    if (!fonts.empty()) return fonts.front().family;
    return {};
#else
    const auto fonts = EnumerateLinuxFonts();
    for (const auto& choice : fonts) {
        if (choice.has_powerline_glyphs) return choice.family;
    }
    if (!fonts.empty()) return fonts.front().family;
    const std::string matched = MatchSingleLinuxFontFamily("monospace");
    if (!matched.empty()) return matched;
    return "DejaVu Sans Mono";
#endif
}

std::string PickBestAutoUiFontFamily() {
#if defined(_WIN32)
    return {};
#elif defined(__APPLE__)
    return {};
#else
    // 优先读取当前 Fontconfig 对 sans-serif 的首个真实匹配族名，确保主窗口与所有子窗口统一读取同一字体源
    return MatchSingleLinuxFontFamily("sans-serif");
#endif
}

} // namespace

std::vector<std::string> DiscoverUiFonts() {
#ifdef _WIN32
    return EnumerateWindowsUiFonts();
#elif defined(__APPLE__)
    return EnumerateMacUiFonts();
#else
    return EnumerateLinuxUiFonts();
#endif
}

std::string ResolveAutoUiFontFamily() {
    static const std::string cached = PickBestAutoUiFontFamily();
    return cached;
}

std::string ResolveUiFontFamily(std::string_view configured_family) {
    const std::string clean = TrimAsciiCopy(configured_family);
    if (!clean.empty()) return clean;
    return ResolveAutoUiFontFamily();
}

std::vector<TerminalFontChoice> DiscoverTerminalFonts() {
#ifdef _WIN32
    return EnumerateWindowsFonts();
#elif defined(__APPLE__)
    return EnumerateMacFonts();
#else
    return EnumerateLinuxFonts();
#endif
}

std::string ResolveAutoTerminalFontFamily() {
    static const std::string cached = PickBestAutoFontFamily();
    return cached;
}

std::string ResolveTerminalFontFamily(std::string_view configured_family) {
    const std::string clean = TrimAsciiCopy(configured_family);
    if (!clean.empty()) return clean;
    return ResolveAutoTerminalFontFamily();
}

} // namespace paniterm::session
