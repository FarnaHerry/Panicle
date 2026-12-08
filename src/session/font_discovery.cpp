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

#else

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

#endif

std::string PickBestAutoFontFamily() {
#if defined(_WIN32)
    const auto fonts = EnumerateWindowsFonts();
    for (const auto& choice : fonts) {
        if (choice.has_powerline_glyphs) return choice.family;
    }
    return {};
#elif defined(__APPLE__)
    const auto fonts = EnumerateMacFonts();
    for (const auto& choice : fonts) {
        if (choice.has_powerline_glyphs) return choice.family;
    }
    return {};
#else
    return "JetBrainsMono Nerd Font Mono, JetBrainsMono Nerd Font, "
           "CaskaydiaCove Nerd Font Mono, CaskaydiaMono Nerd Font Mono, "
           "FiraCode Nerd Font Mono, Hack Nerd Font Mono, MesloLGS NF, "
           "JetBrains Mono, Adwaita Mono, DejaVu Sans Mono, monospace";
#endif
}

} // namespace

std::vector<TerminalFontChoice> DiscoverTerminalFonts() {
#ifdef _WIN32
    return EnumerateWindowsFonts();
#elif defined(__APPLE__)
    return EnumerateMacFonts();
#else
    return DefaultLinuxFontCatalog();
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
