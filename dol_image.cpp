#include "dol_image.h"
#include "wii_dol.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

namespace
{
constexpr size_t kImageBase = 0x80000000;
std::vector<std::unique_ptr<uint8_t[]>> g_moduleImages;   // Image::Map keeps raw pointers, keep the bytes alive

void Grow(Image& image, size_t guestEnd)
{
    if (guestEnd - image.base > image.size) image.size = (uint32_t)(guestEnd - image.base);
}
}

bool IsDolPath(const std::string& path)
{
    if (path.size() < 4) return false;
    std::string ext = path.substr(path.size() - 4);
    for (char& c : ext) c = (char)tolower((unsigned char)c);
    return ext == ".dol";
}

Image DolLoadImage(const uint8_t* data, size_t size)
{
    WiiDol dol;
    WiiDolError e = wii_dol_parse(data, size, &dol);
    if (e != WII_DOL_OK)
    {
        fprintf(stderr, "ERROR: invalid DOL: %s\n", wii_dol_error_string(e));
        return {};
    }
    Image image{};
    image.base = kImageBase;
    image.size = 0;
    image.entry_point = dol.entry_point;
    image.data = std::make_unique<uint8_t[]>(size);
    memcpy(image.data.get(), data, size);
    for (int i = 0; i < dol.section_count; i++)
    {
        const WiiDolSection& s = dol.sections[i];
        char name[16];
        snprintf(name, sizeof(name), "%s%d", s.is_text ? ".text" : ".data", s.is_text ? s.index : s.index - WII_DOL_TEXT_SECTIONS);
        image.Map(name, s.address - kImageBase, s.size, s.is_text ? SectionFlags_Code : SectionFlags_Data,
                  image.data.get() + s.file_offset);
        Grow(image, (size_t)s.address + s.size);
    }
    return image;
}

bool DolAddPrelinkedModules(Image& image, const std::string& path)
{
    std::ifstream f(path);
    if (!f) { fprintf(stderr, "ERROR: cannot read %s\n", path.c_str()); return false; }
    const std::string dir = path.substr(0, path.find_last_of("/\\") + 1);
    struct Sec { uint32_t addr = 0, size = 0; std::string kind; uint32_t index = 0; };
    struct Mod { uint32_t id = 0, load = 0; std::string image; std::vector<Sec> secs; };
    std::vector<Mod> mods;
    std::string line;
    bool inSection = false;
    while (std::getline(f, line))
    {
        if (line.rfind("[[module]]", 0) == 0) { mods.emplace_back(); inSection = false; continue; }
        if (line.rfind("[[module.section]]", 0) == 0) { if (mods.empty()) return false; mods.back().secs.emplace_back(); inSection = true; continue; }
        const size_t eq = line.find(" = ");
        if (eq == std::string::npos || mods.empty()) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 3);
        if (!v.empty() && v.front() == '"') v = v.substr(1, v.size() - 2);
        const uint32_t n = (uint32_t)strtoul(v.c_str(), nullptr, 0);
        Mod& m = mods.back();
        if (inSection)
        {
            Sec& s = m.secs.back();
            if (k == "address") s.addr = n; else if (k == "size") s.size = n; else if (k == "kind") s.kind = v; else if (k == "index") s.index = n;
        }
        else if (k == "id") m.id = n; else if (k == "load_address") m.load = n; else if (k == "image") m.image = v;
    }
    for (const Mod& m : mods)
    {
        std::ifstream bf(dir + m.image, std::ios::binary);
        if (!bf) { fprintf(stderr, "ERROR: cannot read %s%s\n", dir.c_str(), m.image.c_str()); return false; }
        std::vector<char> bytes((std::istreambuf_iterator<char>(bf)), std::istreambuf_iterator<char>());
        auto buf = std::make_unique<uint8_t[]>(bytes.size() ? bytes.size() : 1);
        memcpy(buf.get(), bytes.data(), bytes.size());
        for (const Sec& s : m.secs)
        {
            if (s.kind == "bss" || !s.size) continue;
            if (s.addr < m.load || s.addr - m.load + (size_t)s.size > bytes.size())
            {
                fprintf(stderr, "ERROR: module %u section %u lies outside its image\n", m.id, s.index);
                return false;
            }
            for (const Section& existing : image.sections)
                if (s.addr < existing.base + existing.size && existing.base < (size_t)s.addr + s.size)
                {
                    fprintf(stderr, "ERROR: module %u section %u overlaps %s\n", m.id, s.index, existing.name.c_str());
                    return false;
                }
            char name[32];
            snprintf(name, sizeof(name), ".rel%u.%s%u", m.id, s.kind == "code" ? "text" : "data", s.index);
            image.Map(name, s.addr - image.base, s.size, s.kind == "code" ? SectionFlags_Code : SectionFlags_Data,
                      buf.get() + (s.addr - m.load));
            Grow(image, (size_t)s.addr + s.size);
        }
        g_moduleImages.push_back(std::move(buf));
    }
    return true;
}
